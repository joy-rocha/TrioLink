/**************************************
* @file OfflineBuffer.h
* @addtogroup OfflineBuffer
* @{
***************************************/
#ifndef _OFFLINE_BUFFER_H_
#define _OFFLINE_BUFFER_H_

/**************************************
* INCLUDES NECESSARIOS
***************************************/
#include "AssertTypes.h"

/**************************************
* CONFIGURACOES
***************************************/
/** @addtogroup offlineBuffer_appCfg Configuracoes da aplicacao.
* @brief Define o tamanho do buffer. A memoria usada e
*        dOFFLINE_BUFFER_CAPACITY * dOFFLINE_BUFFER_ITEM_MAX_SIZE bytes.
* @{
***************************************/
/// Quantidade maxima de itens guardados. Ex.: 1800 itens = 1 hora de queda
/// com um item a cada 2 s.
#define dOFFLINE_BUFFER_CAPACITY 1800 // [itens] 1 a 65535
/// Maior tamanho de um item que o buffer aceita guardar.
#define dOFFLINE_BUFFER_ITEM_MAX_SIZE 32 // [bytes] 1 a 65535
/** @} */

/**************************************
* TIPOS DE DADOS PUBLICOS
***************************************/
/// Retornos das funcoes do modulo
typedef enum offlineBufferReturn
{
    /// Operacao concluida com sucesso
    eOFFLINE_BUFFER_RETURN_OK,
    /// Argumento invalido (ponteiro nulo ou tamanho de item fora da faixa)
    eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT,
    /// Init ainda nao foi chamado
    eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED,
    /// O item foi guardado, mas o buffer estava cheio e o item mais antigo foi
    /// descartado para dar lugar a ele
    eOFFLINE_BUFFER_RETURN_OLDEST_DISCARDED,

    eOFFLINE_BUFFER_RETURN_END_ENUM
} offlineBufferReturn_t;

/// Resultado da tentativa de envio de um item, devolvido pela funcao de envio
/// que a aplicacao entrega ao Init
typedef enum offlineBufferSendResult
{
    /// O item foi enviado: sai do buffer e o proximo e tentado
    eOFFLINE_BUFFER_SEND_SENT,
    /// Nao foi possivel enviar agora (ex.: sem conexao): o item continua no
    /// buffer e o esvaziamento para, para tentar de novo na proxima chamada
    eOFFLINE_BUFFER_SEND_RETRY_LATER,
    /// O item nunca podera ser enviado (ex.: dado corrompido): sai do buffer
    /// sem ser enviado e o proximo e tentado
    eOFFLINE_BUFFER_SEND_DISCARD,

    eOFFLINE_BUFFER_SEND_END_ENUM
} offlineBufferSendResult_t;

/**************************************
* PROTOTIPOS PUBLICOS
***************************************/
offlineBufferReturn_t OfflineBuffer_Init(u16 itemSize, offlineBufferSendResult_t (*sendFunc)(const void *item));
offlineBufferReturn_t OfflineBuffer_Push(const void *item);
u16 OfflineBuffer_Flush(u16 maxItems);
u16 OfflineBuffer_GetCount(void);
u32 OfflineBuffer_TakeDroppedCount(void);

#endif /* _OFFLINE_BUFFER_H_ */
/** @} DOXYGEN GROUP TAG END OF FILE */
