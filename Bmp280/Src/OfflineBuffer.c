/**************************************
* @file OfflineBuffer.c
* @addtogroup OfflineBuffer
* @brief Guarda linhas de texto em arquivo quando um destino nao pode
         receber-las agora (ex.: broker MQTT inacessivel), e as reenvia
         de uma vez quando o destino voltar a aceitar.
* @author Caio - No 2
* @details
* \n <b>Ferramentas:</b> generico (Linux, Raspberry Pi 5).
* \n <b>Dependencias:</b>
* - AssertTypes.
* \n <b>Observacoes:</b>
* - Biblioteca singleton: um unico buffer/arquivo por processo, suficiente
*   para o caso de uso atual (sensor/mpu/raw do No 2). Se um dia for
*   necessario bufferizar mais de uma origem de dado ao mesmo tempo, isso
*   exigiria voltar ao padrao de contexto por ponteiro (mesma ressalva
*   documentada em Mpu6500Iio.c para o caso de multiplos sensores).
* - Esta biblioteca NAO conhece MQTT, nem nenhum outro protocolo de envio:
*   ela recebe, em OfflineBuffer_Init(), um PONTEIRO DE FUNCAO
*   (sendCallback) responsavel por tentar entregar uma linha. Isso segue a
*   norma 4.13 (injecao de dependencia via ponteiro de funcao) - aqui o
*   caso de uso se encaixa bem porque o "como entregar" e genuinamente
*   intercambiavel (poderia ser MQTT, HTTP, outro arquivo...), diferente
*   de IioSysfs/MqttWrapper, onde essa injecao nao fazia sentido (ja
*   operam sobre chamadas POSIX padrao, sem HAL de fabricante para
*   desacoplar).
* - Cada linha do arquivo e um payload JSON compacto (sem quebras de
*   linha internas), uma por linha - formato NDJSON simplificado.
* Changelog
* @version <b>1.0.0 - 23/10/2026</b> \n Caio \n Primeira versao,
*          extraida do Main.c do No 2 e generalizada via callback.
* @copyright https://git.assert.ifpb.edu.br/Assert/<repositorio-do-projeto>
**************************************/

/**************************************
* INCLUDES
**************************************/
#include "OfflineBuffer.h"
#include <stdio.h>
#include <string.h>

/**************************************
* DEFINES LOCAIS
**************************************/
/// Sufixo usado para montar o caminho do arquivo temporario, a partir do
/// caminho principal configurado em Init()
#define dOFFLINE_BUFFER_TMP_SUFFIX     ".tmp" // [string]

/**************************************
* CONSTANTES
**************************************/
/* Nao ha constantes internas nesta biblioteca */

/**************************************
* ESTRUTURAS DE DADOS LOCAIS
**************************************/
/// Variaveis internas da biblioteca
static struct
{
    /// Caminho do arquivo principal de linhas pendentes
    char filePath[dOFFLINE_BUFFER_MAX_PATH_LEN];
    /// Caminho do arquivo temporario, montado uma vez em Init()
    char tmpFilePath[dOFFLINE_BUFFER_MAX_PATH_LEN];
    /// Limite de linhas mantidas em disco
    u32 maxLines;
    /// Funcao fornecida pelo chamador para entregar uma linha
    offlineBufferSendCallback_t sendCallback;
    /// Indica se Init() ja foi chamada com sucesso
    bool isInitialized;
} offlineBuffer;

/**************************************
* PROTOTIPOS LOCAIS
**************************************/
static void Offline_Buffer_TrimIfNeeded(void);

/**************************************
* FUNCOES PUBLICAS
**************************************/
/**************************************
/** @brief Configura o caminho do arquivo, o limite de linhas e a funcao
           de entrega usada por OfflineBuffer_Flush().
* @param config: ponteiro para a estrutura de configuracao. Os dados sao
                 copiados; nao e necessario mante-la viva depois do
                 retorno desta funcao.
* @retval eOFFLINE_BUFFER_RETURN_OK se configurado com sucesso.
          eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT se config for dNULL,
          filePath estiver vazio, maxLines for zero, ou sendCallback for
          dNULL.
**************************************/
offlineBufferReturn_t OfflineBuffer_Init(const offlineBufferConfig_t *config)
{
    offlineBufferReturn_t result = eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT;

    if((config == dNULL) || (strlen(config->filePath) == 0) || (config->maxLines == 0) || (config->sendCallback == dNULL))
    {
        result = eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT;
    }
    else
    {
        memset(&offlineBuffer, 0, sizeof(offlineBuffer));

        strncpy(offlineBuffer.filePath, config->filePath, sizeof(offlineBuffer.filePath) - 1);
        snprintf(offlineBuffer.tmpFilePath, sizeof(offlineBuffer.tmpFilePath), "%s%s", config->filePath, dOFFLINE_BUFFER_TMP_SUFFIX);

        offlineBuffer.maxLines = config->maxLines;
        offlineBuffer.sendCallback = config->sendCallback;
        offlineBuffer.isInitialized = true;

        result = eOFFLINE_BUFFER_RETURN_OK;
    }
    return result;
}

/**************************************
/** @brief Acrescenta uma linha ao arquivo de pendentes.
* @param line: conteudo a guardar (string terminada em zero; nao deve
               conter '\n' no meio, ja que o arquivo e um registro por
               linha).
* @param lineLen: tamanho de line, em bytes (nao utilizado diretamente: o
                   conteudo e escrito como string terminada em zero, mas
                   o parametro existe para simetria com o restante da API
                   do projeto e para uma futura validacao de tamanho).
* @retval eOFFLINE_BUFFER_RETURN_OK se a linha foi gravada.
          eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT se line for dNULL.
          eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED se Init() nao foi chamada.
          eOFFLINE_BUFFER_RETURN_FILE_ERROR se o arquivo nao puder ser
          aberto para escrita.
**************************************/
offlineBufferReturn_t OfflineBuffer_Append(const char *line, u32 lineLen)
{
    offlineBufferReturn_t result = eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT;

    (void)lineLen;

    if(line == dNULL)
    {
        result = eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT;
    }
    else if(offlineBuffer.isInitialized == false)
    {
        result = eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED;
    }
    else
    {
        FILE *file = fopen(offlineBuffer.filePath, "a");

        if(file == dNULL)
        {
            result = eOFFLINE_BUFFER_RETURN_FILE_ERROR;
        }
        else
        {
            fprintf(file, "%s\n", line);
            fclose(file);
            Offline_Buffer_TrimIfNeeded();
            result = eOFFLINE_BUFFER_RETURN_OK;
        }
    }
    return result;
}

/**************************************
/** @brief Tenta entregar todas as linhas pendentes, chamando o
           sendCallback configurado em Init() para cada uma. As que
           tiverem sucesso saem do arquivo; as que falharem permanecem,
           na mesma ordem, para a proxima chamada.
* @param sentOut: opcional (pode ser dNULL). Recebe a quantidade de
                  linhas entregues com sucesso.
* @param keptOut: opcional (pode ser dNULL). Recebe a quantidade de
                  linhas que continuam pendentes apos esta chamada.
* @retval eOFFLINE_BUFFER_RETURN_OK se o processamento foi concluido (isto
          inclui o caso de nao haver nada pendente - nao e erro).
          eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED se Init() nao foi chamada.
          eOFFLINE_BUFFER_RETURN_FILE_ERROR se o arquivo temporario usado
          internamente nao puder ser criado.
**************************************/
offlineBufferReturn_t OfflineBuffer_Flush(u32 *sentOut, u32 *keptOut)
{
    offlineBufferReturn_t result = eOFFLINE_BUFFER_RETURN_OK;
    u32 sentLines = 0;
    u32 keptLines = 0;

    if(offlineBuffer.isInitialized == false)
    {
        result = eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED;
    }
    else
    {
        FILE *inFile = fopen(offlineBuffer.filePath, "r");

        if(inFile != dNULL)
        {
            FILE *outFile = fopen(offlineBuffer.tmpFilePath, "w");

            if(outFile == dNULL)
            {
                fclose(inFile);
                result = eOFFLINE_BUFFER_RETURN_FILE_ERROR;
            }
            else
            {
                char line[dOFFLINE_BUFFER_LINE_MAX_LEN];

                while(fgets(line, sizeof(line), inFile) != dNULL)
                {
                    size_t lineLen = strlen(line);

                    if((lineLen > 0) && (line[lineLen - 1] == '\n'))
                    {
                        line[lineLen - 1] = '\0';
                        lineLen--;
                    }

                    if(lineLen > 0)
                    {
                        if(offlineBuffer.sendCallback(line, (u32)lineLen) == true)
                        {
                            sentLines++;
                        }
                        else
                        {
                            fprintf(outFile, "%s\n", line);
                            keptLines++;
                        }
                    }
                }

                fclose(inFile);
                fclose(outFile);

                if(keptLines == 0)
                {
                    remove(offlineBuffer.tmpFilePath);
                    remove(offlineBuffer.filePath);
                }
                else
                {
                    rename(offlineBuffer.tmpFilePath, offlineBuffer.filePath);
                }
            }
        }
    }

    if(sentOut != dNULL)
    {
        *sentOut = sentLines;
    }
    if(keptOut != dNULL)
    {
        *keptOut = keptLines;
    }
    return result;
}

/**************************************
* FUNCOES LOCAIS
**************************************/
/**************************************
/** @brief Garante que o arquivo nao cresca sem limite: se passar de
           offlineBuffer.maxLines, descarta as linhas mais ANTIGAS.
* @param Nenhum.
* @retval Nenhum.
**************************************/
static void Offline_Buffer_TrimIfNeeded(void)
{
    FILE *countFile = fopen(offlineBuffer.filePath, "r");

    if(countFile != dNULL)
    {
        char line[dOFFLINE_BUFFER_LINE_MAX_LEN];
        u32 totalLines = 0;

        while(fgets(line, sizeof(line), countFile) != dNULL)
        {
            totalLines++;
        }

        if(totalLines <= offlineBuffer.maxLines)
        {
            fclose(countFile);
        }
        else
        {
            u32 linesToSkip = totalLines - offlineBuffer.maxLines;
            u32 currentIndex = 0;
            FILE *outFile;

            rewind(countFile);
            outFile = fopen(offlineBuffer.tmpFilePath, "w");

            if(outFile == dNULL)
            {
                fclose(countFile);
            }
            else
            {
                while(fgets(line, sizeof(line), countFile) != dNULL)
                {
                    if(currentIndex >= linesToSkip)
                    {
                        fputs(line, outFile);
                    }
                    currentIndex++;
                }
                fclose(countFile);
                fclose(outFile);
                rename(offlineBuffer.tmpFilePath, offlineBuffer.filePath);

                fprintf(stderr, "[OfflineBuffer] AVISO: limite de %u linhas atingido; descartadas as %u mais antigas.\n",
                        (unsigned int)offlineBuffer.maxLines, (unsigned int)linesToSkip);
            }
        }
    }
}
/** @} DOXYGEN GROUP TAG END OF FILE */
