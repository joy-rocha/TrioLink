/**************************************
* @file Main.c
* @brief Programa do No 1: le o sensor BMP280, calcula a media movel, monta
         o JSON e publica em sensor/bmp/raw a cada 2 segundos. Publica o
         proprio status em status/rasp1 e imprime os status dos outros nos.
* @details
* \n <b>Observacoes:</b>
* - Conexao COM TLS e USUARIO/SENHA configurados.
* - Encerrar com Ctrl+C (desconexao limpa, o Last Will NAO e disparado).
* - Se o sensor BMP280 nao puder ser lido, publica status/rasp1 = OFFLINE
*   (retain) e volta a publicar ONLINE assim que a leitura for retomada.
* - Se o broker cair, as leituras (o proprio payload JSON) sao guardadas em
*   arquivo texto, uma por linha, via OfflineBuffer. Quando a conexao volta,
*   todas as pendentes sao reenviadas de uma vez em sensor/bmp/raw, ANTES
*   das novas leituras (a ordem cronologica e mantida).
* - O payload de status segue o schema: {"timestamp":<ms>,"Status":"ONLINE"}.
* - Compilar com: -lmosquitto (ou a lib usada na MqttWrapper) -lcjson -lm
**************************************/

#include "MqttWrapper.h"
#include "BspSensorBmp280.h"
#include "SensorBmp280.h"
#include "JsonBmp280.h"
#include "OfflineBuffer.h"
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define dTEST_BROKER_PORT            8883
#define dTEST_CLIENT_ID              "no1"
#define dNODE1_MQTT_USERNAME         "no1"
#define dNODE1_MQTT_PASSWORD         "triolink"   // CONFIRMAR a senha do no1
#define dNODE1_CA_FILE_PATH          "/etc/mosquitto/certs/ca.crt" 

/// Topicos onde vamos escutar (status dos outros nos, conforme a tabela de topicos)
#define dTEST_TOPIC_SUB_STATUS_RASP2 "status/rasp2"
#define dTEST_TOPIC_SUB_STATUS_RASP3 "status/rasp3"

/// Topico onde vamos publicar os dados do BMP280 (QoS 0, sem retain)
#define dTEST_TOPIC_PUB              "sensor/bmp/raw"
/// Topico de status deste no (QoS 1, retain)
#define dTEST_TOPIC_STATUS           "status/rasp1"
#define dTEST_PUBLISH_PERIOD_SECONDS 2    
#define dTEST_CONNECT_TIMEOUT_MS     5000 
#define dTEST_CONNECT_POLL_MS        100  
/// Pausa entre tentativas de conexao inicial com o broker
#define dTEST_CONNECT_RETRY_SECONDS  5
/// Tamanho do buffer do JSON de status
#define dTEST_STATUS_BUFFER_SIZE     64
/// Arquivo texto com as leituras pendentes (payload JSON, uma por linha).
/// /var/tmp sobrevive a reboot (diferente de /tmp, que costuma ser limpo)
#define dTEST_OFFLINE_FILE_PATH      "/var/tmp/bmp280_pendentes.txt"
/// Maximo de linhas guardadas (~90 bytes cada). A 1 leitura a cada 2 s,
/// 5000 linhas cobrem cerca de 2h45 de broker fora do ar. Passou disso, as
/// mais antigas sao descartadas.
#define dTEST_OFFLINE_MAX_LINES      5000
#define dTEST_MS_PER_SECOND          1000
#define dTEST_NS_PER_MS              1000000

static struct
{
    volatile sig_atomic_t stopRequested;
    /// Resultado da ultima leitura do sensor (true = sensor respondendo)
    bool isSensorOk;
    /// true se o status atual (ONLINE/OFFLINE) ja esta publicado no broker
    bool isStatusSynced;
    /// Estado da conexao na iteracao anterior (detecta a reconexao)
    bool wasConnected;
    /// true se pode haver leituras no arquivo esperando reenvio
    bool hasPendingData;
} mainTest;

static void Main_SignalHandler(int signalNumber);
static void Main_OnMessageReceived(const char *topic, const char *payload, u32 payloadLen);
static bool Main_WaitForConnection(void);
static bool Main_ConnectToBroker(const mqttWrapperConfig_t *config);
static bool Main_PublishSensorData(u32 counter);
static void Main_InitOfflineBuffer(void);
static bool Main_SendBufferedLine(const char *line, u32 lineLen);
static bool Main_ReadSensor(sensorBmp280Data_t *outData, u32 counter);
static void Main_UpdateNodeStatus(bool isSensorOk, bool isConnected);
static void Main_FlushPending(void);
static bool Main_DeliverReading(const sensorBmp280Data_t *data, bool isConnected, u32 counter);
static void Main_StoreReading(const char *json, u16 jsonLen, u32 counter);
static bool Main_BuildStatusPayload(char *outBuffer, u16 outBufferSize, const char *status);
static bool Main_PublishStatus(const char *status);

int main(int argc, char *argv[])
{
    int returnCode = 0;
    mqttWrapperConfig_t config;
    char willPayload[dTEST_STATUS_BUFFER_SIZE];
    u32 counter = 0;

    if(argc != 2)
    {
        fprintf(stderr, "Uso: %s <ip_do_broker>\n", argv[0]);
        return 1;
    }

    memset(&config, 0, sizeof(config));
    mainTest.stopRequested = 0;
    mainTest.isSensorOk = true;
    mainTest.isStatusSynced = true;   // o ONLINE inicial e publicado em main()
    mainTest.wasConnected = true;     // main() so segue apos conectar
    mainTest.hasPendingData = true;   // pode haver sobra de uma execucao anterior

    signal(SIGINT, Main_SignalHandler);
    Main_InitOfflineBuffer();

    strncpy(config.brokerHost, argv[1], sizeof(config.brokerHost) - 1);
    config.brokerPort = dTEST_BROKER_PORT;
    strcpy(config.clientId, dTEST_CLIENT_ID);
    
    strcpy(config.username, dNODE1_MQTT_USERNAME);
    strcpy(config.password, dNODE1_MQTT_PASSWORD);
    
    config.useTls = true;
    strncpy(config.caFilePath, dNODE1_CA_FILE_PATH, sizeof(config.caFilePath) - 1);

    // Last Will em JSON, conforme o schema (timestamp = instante da conexao)
    Main_BuildStatusPayload(willPayload, (u16)sizeof(willPayload), "OFFLINE");
    strcpy(config.willTopic, dTEST_TOPIC_STATUS);
    strcpy(config.willPayload, willPayload);
    config.willQos = eMQTT_WRAPPER_QOS_1;
    config.willRetain = true;
    config.messageCallback = Main_OnMessageReceived;

    printf("[main] Inicializando sensor BMP280 ...\n");

    if(BspSensorBmp280_Init() != eBSP_SENSOR_BMP280_RETURN_OK)
    {
        fprintf(stderr, "[main] ERRO: BspSensorBmp280_Init falhou. Sensor habilitado no device tree?\n");
        returnCode = 1;
    }
    else
    {
        printf("[main] Conectando em %s:%d ...\n", config.brokerHost, dTEST_BROKER_PORT);

        // Tenta conectar indefinidamente (ate conseguir ou Ctrl+C)
        if(Main_ConnectToBroker(&config) == false)
        {
            printf("\n[main] Encerrado antes de conectar.\n");
        }
        else
        {
            printf("[main] Conectado. Assinando %s e %s\n", dTEST_TOPIC_SUB_STATUS_RASP2, dTEST_TOPIC_SUB_STATUS_RASP3);

            if(Mqtt_Wrapper_Subscribe(dTEST_TOPIC_SUB_STATUS_RASP2, eMQTT_WRAPPER_QOS_1) != eMQTT_WRAPPER_RETURN_OK)
            {
                fprintf(stderr, "[main] AVISO: falha ao assinar %s\n", dTEST_TOPIC_SUB_STATUS_RASP2);
            }

            if(Mqtt_Wrapper_Subscribe(dTEST_TOPIC_SUB_STATUS_RASP3, eMQTT_WRAPPER_QOS_1) != eMQTT_WRAPPER_RETURN_OK)
            {
                fprintf(stderr, "[main] AVISO: falha ao assinar %s\n", dTEST_TOPIC_SUB_STATUS_RASP3);
            }

            Main_PublishStatus("ONLINE");

            while(mainTest.stopRequested == 0)
            {
                counter++;
                Main_PublishSensorData(counter);
                sleep(dTEST_PUBLISH_PERIOD_SECONDS);
            }

            printf("\n[main] Encerrando...\n");
            Main_PublishStatus("OFFLINE");
            Mqtt_Wrapper_Deinit();
        }
    }
    return returnCode;
}

static void Main_SignalHandler(int signalNumber)
{
    (void)signalNumber;
    mainTest.stopRequested = 1;
}

static void Main_OnMessageReceived(const char *topic, const char *payload, u32 payloadLen)
{
    printf("[callback] Recebido em '%s': %.*s\n", topic, (int)payloadLen, payload);
}

static bool Main_WaitForConnection(void)
{
    bool isConnected = false;
    u32 waitedMs = 0;

    while((isConnected == false) && (waitedMs < dTEST_CONNECT_TIMEOUT_MS))
    {
        Mqtt_Wrapper_IsConnected(&isConnected);

        if(isConnected == false)
        {
            usleep(dTEST_CONNECT_POLL_MS * 1000);
            waitedMs += dTEST_CONNECT_POLL_MS;
        }
    }
    return isConnected;
}

/**************************************
* @brief Tenta conectar ao broker repetidamente, ate conseguir ou ate o
*        usuario pedir para encerrar (Ctrl+C).
* @param config: configuracao de conexao ja preenchida.
* @retval true se conectou; false se foi interrompido antes de conectar.
***************************************/
static bool Main_ConnectToBroker(const mqttWrapperConfig_t *config)
{
    bool isConnected = false;

    while((isConnected == false) && (mainTest.stopRequested == 0))
    {
        if(Mqtt_Wrapper_Init(config) != eMQTT_WRAPPER_RETURN_OK)
        {
            fprintf(stderr, "[main] AVISO: Mqtt_Wrapper_Init falhou. O broker esta rodando? Nova tentativa em %d s ...\n", dTEST_CONNECT_RETRY_SECONDS);
        }
        else if(Main_WaitForConnection() == false)
        {
            fprintf(stderr, "[main] AVISO: broker nao confirmou a conexao a tempo. Nova tentativa em %d s ...\n", dTEST_CONNECT_RETRY_SECONDS);
            Mqtt_Wrapper_Deinit();
        }
        else
        {
            isConnected = true;
        }

        if(isConnected == false)
        {
            sleep(dTEST_CONNECT_RETRY_SECONDS);
        }
    }

    return isConnected;
}

/**************************************
* @brief Monta o JSON de status: {"timestamp":<ms>,"Status":"<status>"}.
* @param outBuffer: buffer que recebe o texto (terminado em nulo).
* @param outBufferSize: tamanho do buffer, em bytes.
* @param status: "ONLINE" ou "OFFLINE".
* @retval true se o JSON foi montado; false caso contrario.
***************************************/
static bool Main_BuildStatusPayload(char *outBuffer, u16 outBufferSize, const char *status)
{
    bool isValid = false;
    struct timespec now;
    s64 timestampMs = 0;
    int written = 0;

    if(clock_gettime(CLOCK_REALTIME, &now) == 0)
    {
        timestampMs = ((s64)now.tv_sec * dTEST_MS_PER_SECOND) + ((s64)now.tv_nsec / dTEST_NS_PER_MS);
        written = snprintf(outBuffer, outBufferSize, "{\"timestamp\":%lld,\"Status\":\"%s\"}", (long long)timestampMs, status);

        if((written > 0) && (written < outBufferSize))
        {
            isValid = true;
        }
    }

    return isValid;
}

/**************************************
* @brief Publica o status deste no em status/rasp1 (QoS 1, retain).
* @param status: "ONLINE" ou "OFFLINE".
* @retval true se publicou com sucesso; false caso contrario.
***************************************/
static bool Main_PublishStatus(const char *status)
{
    bool isPublished = false;
    char payload[dTEST_STATUS_BUFFER_SIZE];

    if(Main_BuildStatusPayload(payload, (u16)sizeof(payload), status) == true)
    {
        if(Mqtt_Wrapper_Publish(dTEST_TOPIC_STATUS, payload, (u32)strlen(payload), eMQTT_WRAPPER_QOS_1, true) == eMQTT_WRAPPER_RETURN_OK)
        {
            isPublished = true;
        }
    }

    return isPublished;
}

/**************************************
* @brief Configura o arquivo de leituras pendentes. Falha aqui nao impede o
*        programa de rodar (apenas nao havera bufferizacao offline).
***************************************/
static void Main_InitOfflineBuffer(void)
{
    offlineBufferConfig_t bufferConfig;

    memset(&bufferConfig, 0, sizeof(bufferConfig));
    strncpy(bufferConfig.filePath, dTEST_OFFLINE_FILE_PATH, sizeof(bufferConfig.filePath) - 1);
    bufferConfig.maxLines = dTEST_OFFLINE_MAX_LINES;
    bufferConfig.sendCallback = Main_SendBufferedLine;

    if(OfflineBuffer_Init(&bufferConfig) != eOFFLINE_BUFFER_RETURN_OK)
    {
        fprintf(stderr, "[main] AVISO: OfflineBuffer_Init falhou; leituras NAO serao guardadas se o broker cair.\n");
    }
}

/**************************************
* @brief Callback do OfflineBuffer: tenta publicar uma linha guardada em
*        sensor/bmp/raw (mesmo topico e QoS das leituras ao vivo).
* @param line: payload JSON guardado (terminado em nulo, sem o \n).
* @param lineLen: tamanho de line, em bytes.
* @retval true se publicou (a linha sai do arquivo); false se a conexao
*         estiver fora ou a publicacao falhar (a linha continua guardada).
***************************************/
static bool Main_SendBufferedLine(const char *line, u32 lineLen)
{
    bool isSent = false;
    bool isConnected = false;

    Mqtt_Wrapper_IsConnected(&isConnected);

    if(isConnected == true)
    {
        if(Mqtt_Wrapper_Publish(dTEST_TOPIC_PUB, line, lineLen, eMQTT_WRAPPER_QOS_0, false) == eMQTT_WRAPPER_RETURN_OK)
        {
            isSent = true;
        }
    }
    return isSent;
}

/**************************************
* @brief Le o sensor e a media movel.
* @param outData: recebe os dados medios.
* @param counter: numero da iteracao (apenas para o log).
* @retval true se o sensor respondeu e ha dado valido; false caso contrario.
***************************************/
static bool Main_ReadSensor(sensorBmp280Data_t *outData, u32 counter)
{
    bool isOk = false;

    if(SensorBmp280_Update() != eSENSOR_BMP280_RETURN_OK)
    {
        printf("[main] FALHA ao ler o sensor #%u\n", counter);
    }
    else if(SensorBmp280_GetAverageData(outData) == false)
    {
        printf("[main] FALHA: sem dados medios #%u\n", counter);
    }
    else
    {
        isOk = true;
    }
    return isOk;
}

/**************************************
* @brief Mantem status/rasp1 coerente com o estado do sensor: publica
*        OFFLINE quando o sensor para de responder e ONLINE quando volta.
*        So publica quando o estado muda ou apos uma reconexao com o
*        broker (o status pode ter ficado desatualizado la). Se a
*        publicacao nao for possivel agora, tenta de novo no proximo ciclo.
* @param isSensorOk: resultado da leitura do sensor neste ciclo.
* @param isConnected: estado atual da conexao com o broker.
***************************************/
static void Main_UpdateNodeStatus(bool isSensorOk, bool isConnected)
{
    if(isSensorOk != mainTest.isSensorOk)
    {
        mainTest.isSensorOk = isSensorOk;
        mainTest.isStatusSynced = false;
    }

    if((isConnected == true) && (mainTest.wasConnected == false))
    {
        mainTest.isStatusSynced = false;
    }

    // So publica com conexao ativa: com QoS 1 a libmosquitto aceitaria a
    // mensagem mesmo desconectada e enfileiraria, mascarando o estado real
    if((isConnected == true) && (mainTest.isStatusSynced == false))
    {
        const char *status = (mainTest.isSensorOk == true) ? "ONLINE" : "OFFLINE";

        if(Main_PublishStatus(status) == true)
        {
            mainTest.isStatusSynced = true;
            printf("[main] Status publicado em %s: %s\n", dTEST_TOPIC_STATUS, status);
        }
    }
}

/**************************************
* @brief Reenvia de uma vez todas as leituras guardadas em arquivo.
***************************************/
static void Main_FlushPending(void)
{
    u32 sentLines = 0;
    u32 keptLines = 0;

    if(OfflineBuffer_Flush(&sentLines, &keptLines) != eOFFLINE_BUFFER_RETURN_OK)
    {
        fprintf(stderr, "[main] AVISO: falha ao reenviar leituras pendentes.\n");
    }
    else
    {
        if((sentLines > 0) || (keptLines > 0))
        {
            printf("[main] Reenvio de pendentes: %u enviadas, %u continuam guardadas\n", sentLines, keptLines);
        }
        mainTest.hasPendingData = (keptLines > 0);
    }
}

/**************************************
* @brief Guarda uma leitura (o proprio payload JSON) no arquivo de pendentes.
***************************************/
static void Main_StoreReading(const char *json, u16 jsonLen, u32 counter)
{
    if(OfflineBuffer_Append(json, jsonLen) == eOFFLINE_BUFFER_RETURN_OK)
    {
        mainTest.hasPendingData = true;
        printf("[main] Leitura #%u guardada em %s: %s\n", counter, dTEST_OFFLINE_FILE_PATH, json);
    }
    else
    {
        fprintf(stderr, "[main] ERRO: leitura #%u perdida (falha ao gravar o arquivo de pendentes)\n", counter);
    }
}

/**************************************
* @brief Monta o JSON da leitura e o publica; se nao for possivel (broker
*        fora, publicacao falhou ou ainda ha pendentes mais antigas), guarda
*        em arquivo para manter a ordem cronologica no reenvio.
* @param data: dados medios do sensor.
* @param isConnected: estado atual da conexao com o broker.
* @param counter: numero da iteracao (apenas para o log).
* @retval true se publicou ao vivo; false se foi guardada (ou deu erro).
***************************************/
static bool Main_DeliverReading(const sensorBmp280Data_t *data, bool isConnected, u32 counter)
{
    bool isPublished = false;
    char json[dJSON_BMP280_BUFFER_SIZE];
    u16 jsonLen = 0;
    jsonBmp280Payload_t jsonPayload;

    jsonPayload.timestamp = data->timestamp;
    jsonPayload.temperature = data->temperature;
    jsonPayload.pressure = data->pressure;
    jsonPayload.altitude = data->altitude;

    if(JsonBmp280_Build(&jsonPayload, json, (u16)sizeof(json), &jsonLen) != eJSON_BMP280_RETURN_OK)
    {
        printf("[main] FALHA ao montar o JSON #%u\n", counter);
    }
    else
    {
        if((isConnected == true) && (mainTest.hasPendingData == false))
        {
            if(Mqtt_Wrapper_Publish(dTEST_TOPIC_PUB, json, (u32)jsonLen, eMQTT_WRAPPER_QOS_0, false) == eMQTT_WRAPPER_RETURN_OK)
            {
                printf("[main] Publicado em %s #%u: %s\n", dTEST_TOPIC_PUB, counter, json);
                isPublished = true;
            }
        }

        if(isPublished == false)
        {
            Main_StoreReading(json, jsonLen, counter);
        }
    }
    return isPublished;
}

/**************************************
* @brief Um ciclo do no: le o sensor, atualiza o status, reenvia pendentes
*        (se conectado) e publica/guarda a leitura atual.
* @param counter: numero da iteracao (apenas para o log).
* @retval true se a leitura foi publicada ao vivo; false caso contrario.
***************************************/
static bool Main_PublishSensorData(u32 counter)
{
    bool isPublished = false;
    bool isConnected = false;
    bool isSensorOk = false;
    sensorBmp280Data_t data;

    isSensorOk = Main_ReadSensor(&data, counter);
    Mqtt_Wrapper_IsConnected(&isConnected);

    Main_UpdateNodeStatus(isSensorOk, isConnected);

    // Pendentes saem ANTES da leitura atual, para manter a ordem cronologica
    if((isConnected == true) && (mainTest.hasPendingData == true))
    {
        Main_FlushPending();
    }

    if(isSensorOk == true)
    {
        isPublished = Main_DeliverReading(&data, isConnected, counter);
    }

    mainTest.wasConnected = isConnected;

    return isPublished;
}
