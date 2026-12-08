/**************************************
* @file OfflineBuffer.h
* @addtogroup OfflineBuffer
* @{
**************************************/
#ifndef _OFFLINE_BUFFER_H_
#define _OFFLINE_BUFFER_H_

/**************************************
* INCLUDES NECESSARIOS
**************************************/
#include "AssertTypes.h"

/**************************************
* CONFIGURACOES
**************************************/
/// Tamanho maximo de uma linha guardada/lida (payload + folga)
#define dOFFLINE_BUFFER_LINE_MAX_LEN    320 // [bytes]

/**************************************
* DEFINES PUBLICOS
**************************************/
/// Tamanho maximo do caminho de arquivo aceito em Init()
#define dOFFLINE_BUFFER_MAX_PATH_LEN    200 // [bytes]

/**************************************
* TIPOS DE DADOS PUBLICOS
**************************************/
/// Possiveis retornos das funcoes desta biblioteca
typedef enum
{
    eOFFLINE_BUFFER_RETURN_OK,
    eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT,
    eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED,
    eOFFLINE_BUFFER_RETURN_FILE_ERROR,

    eOFFLINE_BUFFER_RETURN_END_ENUM
} offlineBufferReturn_t;

/// Funcao fornecida pelo chamador em OfflineBuffer_Init(), responsavel por
/// de fato ENTREGAR uma linha guardada (publicar via MQTT, enviar por
/// outro canal, etc.). Esta biblioteca nao sabe nada sobre MQTT: ela so
/// guarda texto em arquivo e chama esta funcao na hora de tentar reenviar.
/// @param line: a linha a ser entregue (string terminada em zero, sem o \n).
/// @param lineLen: tamanho de line, em bytes, sem contar o terminador.
/// @retval true se a entrega teve sucesso (a linha sai do arquivo).
///         false se falhou (a linha permanece guardada para a proxima
///         tentativa de OfflineBuffer_Flush()).
typedef bool (*offlineBufferSendCallback_t)(const char *line, u32 lineLen);

/// Parametros de configuracao passados a OfflineBuffer_Init()
typedef struct
{
    /// Caminho do arquivo onde as linhas pendentes ficam guardadas
    char filePath[dOFFLINE_BUFFER_MAX_PATH_LEN];
    /// Quantidade maxima de linhas mantidas em disco. Se um Append()
    /// ultrapassar esse limite, as linhas mais ANTIGAS sao descartadas
    /// (FIFO), mantendo as mais recentes.
    u32 maxLines;
    /// Funcao chamada por OfflineBuffer_Flush() para cada linha guardada
    offlineBufferSendCallback_t sendCallback;
} offlineBufferConfig_t;

/**************************************
* PROTOTIPOS PUBLICOS
**************************************/
offlineBufferReturn_t OfflineBuffer_Init(const offlineBufferConfig_t *config);
offlineBufferReturn_t OfflineBuffer_Append(const char *line, u32 lineLen);
offlineBufferReturn_t OfflineBuffer_Flush(u32 *sentOut, u32 *keptOut);

#endif /* _OFFLINE_BUFFER_H_ */
/** @} DOXYGEN GROUP TAG END OF FILE */
