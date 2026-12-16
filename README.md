Nó 1 - Sensor BMP280 (TrioLink, Desafio 1)

O Nó 1 é o primeiro Raspberry Pi 5 da cascata do projeto TrioLink. Ele lê um sensor de temperatura e pressão (BMP280), suaviza os valores e os publica por MQTT para os outros nós.

O que ele faz
Lê o sensor BMP280 a cada 2 segundos (temperatura e pressão).
Calcula a altitude a partir da pressão.
Faz a média móvel das últimas 15 leituras, para reduzir o ruído.
Monta um JSON com os dados.
Publica o JSON no broker MQTT, no tópico sensor/bmp/raw.
Informa seu status (ONLINE ou OFFLINE) no tópico status/rasp1.
Escuta o status dos outros nós (status/rasp2 e status/rasp3) e imprime na tela.

Se o broker cair, as leituras são guardadas em um arquivo e reenviadas, em ordem, quando a conexão voltar.

Fluxo
BMP280 -> kernel (IIO/sysfs) -> BspSensorBmp280 -> SensorBmp280 (conversão + média)
       -> JsonBmp280 -> MqttWrapper -> broker (sensor/bmp/raw)
                            |
                  broker fora? -> OfflineBuffer (arquivo) -> reenvia depois
Estrutura
Pasta / arquivo	Função
Bmp280/Src/main_no1.c	Programa principal: conecta, lê, publica
Bmp280/Src/BspSensorBmp280.c	Acha o sensor no kernel e lê temperatura e pressão
Bmp280/Src/SensorBmp280.c	Converte unidades, calcula altitude, guarda a última leitura e as médias
janela_de_amostragem/	SimpleMovingAvg: média móvel de 15 amostras
json_schema/	JsonBmp280: gera o JSON do tópico sensor/bmp/raw
buffer_ram/	Versão alternativa do OfflineBuffer, guardando em RAM (não usada pelo Makefile)
Bmp280/Src/OfflineBuffer.c	Guarda leituras em arquivo quando não há conexão
Bmp280/Src/MqttWrapper.c	Conexão MQTT (TLS, usuário/senha, Last Will, reconexão)
Bmp280/Inc/AssertTypes.h	Tipos padrão do Assert (u8, s64, dNULL...)
Formato do JSON publicado
json
{"timestamp":1789335000123,"temperature":25.43,"pressure":101325.2,"altitude":12.7}
timestamp: Unix em milissegundos (UTC), do instante da leitura
temperature: °C
pressure: Pa
altitude: m

Status do nó:

json
{"timestamp":1789335000123,"Status":"ONLINE"}
Tópicos MQTT
Tópico	Ação	QoS	Retain
sensor/bmp/raw	publica	0	não
status/rasp1	publica	1	sim
status/rasp2	assina	1	-
status/rasp3	assina	1	-

O Last Will de status/rasp1 é OFFLINE: se o nó cair sem se despedir, o broker publica isso automaticamente.

Requisitos
Raspberry Pi 5 com Raspberry Pi OS
Sensor habilitado no device tree (overlay i2c-sensor com o parâmetro bmp280)
Pacotes: libcjson-dev e libmosquitto-dev
Hora do sistema sincronizada (para o timestamp ser correto)
Certificado da CA em /etc/mosquitto/certs/ca.crt
Como compilar e executar
bash
cd Bmp280
make
./bmp280 <ip_do_broker>

Exemplo:

bash
./bmp280 192.168.10.141

Comandos úteis do Makefile: make run, make clean, make rebuild.

Observações:

O IP do broker é passado como parâmetro. Sem ele, o programa mostra como usar e sai.
Se o broker estiver fora do ar na partida, o programa fica tentando conectar a cada 5 s até conseguir.
Para encerrar, use Ctrl+C. A desconexão é limpa e o nó publica OFFLINE.
Configurações principais (em main_no1.c)
Define	Valor	Significado
dTEST_BROKER_PORT	8883	Porta do broker (TLS)
dTEST_CLIENT_ID	no1	Identificador deste cliente
dTEST_PUBLISH_PERIOD_SECONDS	2	Intervalo entre leituras
dTEST_OFFLINE_FILE_PATH	/var/tmp/bmp280_pendentes.txt	Arquivo das leituras pendentes
dTEST_OFFLINE_MAX_LINES	5000	Máximo de leituras guardadas (cerca de 2h45 de queda)
dSIMPLE_MOVING_AVG_WINDOW_SIZE	15	Tamanho da janela da média móvel