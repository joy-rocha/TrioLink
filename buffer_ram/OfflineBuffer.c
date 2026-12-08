/**************************************
* @file OfflineBuffer.c
* @addtogroup OfflineBuffer
* @brief Buffer FIFO na RAM para guardar itens que nao puderam ser enviados
*        (ex.: sem conexao) e entrega-los, do mais antigo para o mais novo,
*        quando o envio voltar a funcionar.
* @author Luis Eduardo
* @details
* \n <b>Ferramentas:</b>
* - Generic.
* \n <b>Dependencias:</b>
* - AssertTypes.
* \n <b>Observacoes:</b>
* - Nao conhece o tipo do item nem como ele e enviado: o item e tratado como
*   uma sequencia de bytes de tamanho fixo (informado no Init) e o envio e feito
*   por uma funcao injetada no Init (regra 4.13 das normas). Por isso o mesmo
*   arquivo serve para qualquer sensor ou mensagem;
* - Um item so sai do buffer depois que a funcao de envio responde
*   eOFFLINE_BUFFER_SEND_SENT (ou _DISCARD). Com _RETRY_LATER ele fica, e todos
*   os itens atras dele tambem, preservando a ordem cronologica;
* - Se o buffer encher, o item mais antigo e descartado para guardar o novo;
* - O buffer fica na RAM: se o programa ou a maquina reiniciar, o conteudo
*   e perdido;
* - Existe um unico buffer por programa (biblioteca singleton);
* - Nao e reentrante: Push, Flush e as demais funcoes devem ser chamadas da
*   mesma thread, e a funcao de envio nao pode chamar Push nem Flush.
***************************************/

/**************************************
* INCLUDES
***************************************/
#include "OfflineBuffer.h"
#include <string.h>

/**************************************
* DEFINES LOCAIS (fixos, apenas auxiliar para calculos)
***************************************/
/// Menor capacidade valida
#define dCAPACITY_MIN 1
/// Maior capacidade valida (os indices do buffer sao u16)
#define dCAPACITY_MAX 65535
/// Menor tamanho de item valido
#define dITEM_SIZE_MIN 1
/// Maior tamanho de item valido
#define dITEM_SIZE_MAX 65535

// Verificacao de integridade das configuracoes
#if (dOFFLINE_BUFFER_CAPACITY < dCAPACITY_MIN) || (dOFFLINE_BUFFER_CAPACITY > dCAPACITY_MAX)
    #error "dOFFLINE_BUFFER_CAPACITY fora da faixa permitida (1 a 65535)."
#endif

#if (dOFFLINE_BUFFER_ITEM_MAX_SIZE < dITEM_SIZE_MIN) || (dOFFLINE_BUFFER_ITEM_MAX_SIZE > dITEM_SIZE_MAX)
    #error "dOFFLINE_BUFFER_ITEM_MAX_SIZE fora da faixa permitida (1 a 65535)."
#endif

/**************************************
* ESTRUTURAS DE DADOS LOCAIS
***************************************/
/// Variaveis internas do modulo
static struct
{
    /// Area onde os itens ficam guardados (fila circular)
    u8 storage[dOFFLINE_BUFFER_CAPACITY][dOFFLINE_BUFFER_ITEM_MAX_SIZE];
    /// Tamanho de cada item, em bytes (definido no Init)
    u16 itemSize;
    /// Posicao do item mais antigo
    u16 head;
    /// Posicao da proxima escrita
    u16 tail;
    /// Quantidade de itens guardados
    u16 count;
    /// Itens descartados por buffer cheio desde a ultima leitura
    u32 droppedCount;
    /// Indica se o Init ja foi chamado com sucesso
    bool isInitialized;
    /// Ponteiros de funcoes externas injetados no Init
    struct
    {
        offlineBufferSendResult_t (*send)(const void *item);
    } functions;
} offlineBuffer;

/**************************************
* PROTOTIPOS LOCAIS
***************************************/
static void OfflineBuffer_Pop(void);

/**************************************
* FUNCOES PUBLICAS
***************************************/
/**************************************
/** @brief Inicializa o buffer, esvaziando-o, e recebe a funcao de envio.
* @param itemSize: tamanho de cada item, em bytes (1 a
*        dOFFLINE_BUFFER_ITEM_MAX_SIZE). Use sizeof do tipo guardado.
* @param sendFunc: funcao que tenta enviar um item. Recebe um ponteiro para o
*        item (valido so durante a chamada) e responde com um
*        offlineBufferSendResult_t.
* @retval eOFFLINE_BUFFER_RETURN_OK em caso de sucesso;
*         eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT se sendFunc for nulo ou
*         itemSize estiver fora da faixa.
* @details Chamar de novo descarta o que estava guardado.
***************************************/
offlineBufferReturn_t OfflineBuffer_Init(u16 itemSize, offlineBufferSendResult_t (*sendFunc)(const void *item))
{
    offlineBufferReturn_t result = eOFFLINE_BUFFER_RETURN_OK;

    if((sendFunc == dNULL) || (itemSize < dITEM_SIZE_MIN) || (itemSize > dOFFLINE_BUFFER_ITEM_MAX_SIZE))
    {
        result = eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT;
    }
    else
    {
        offlineBuffer.itemSize = itemSize;
        offlineBuffer.head = 0;
        offlineBuffer.tail = 0;
        offlineBuffer.count = 0;
        offlineBuffer.droppedCount = 0;
        offlineBuffer.functions.send = sendFunc;
        offlineBuffer.isInitialized = true;
    }

    return result;
}

/**************************************
/** @brief Guarda um item no fim do buffer.
* @param item: ponteiro para o item. Sao copiados itemSize bytes (o ponteiro
*        nao precisa continuar valido depois).
* @retval eOFFLINE_BUFFER_RETURN_OK em caso de sucesso;
*         eOFFLINE_BUFFER_RETURN_OLDEST_DISCARDED se o item foi guardado mas o
*         buffer estava cheio e o mais antigo foi descartado;
*         eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED se o Init nao foi chamado;
*         eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT se item for nulo.
***************************************/
offlineBufferReturn_t OfflineBuffer_Push(const void *item)
{
    offlineBufferReturn_t result = eOFFLINE_BUFFER_RETURN_OK;

    if(offlineBuffer.isInitialized == false)
    {
        result = eOFFLINE_BUFFER_RETURN_NOT_INITIALIZED;
    }
    else if(item == dNULL)
    {
        result = eOFFLINE_BUFFER_RETURN_INVALID_ARGUMENT;
    }
    else
    {
        if(offlineBuffer.count >= dOFFLINE_BUFFER_CAPACITY)
        {
            OfflineBuffer_Pop();
            offlineBuffer.droppedCount++;
            result = eOFFLINE_BUFFER_RETURN_OLDEST_DISCARDED;
        }

        memcpy(offlineBuffer.storage[offlineBuffer.tail], item, offlineBuffer.itemSize);
        offlineBuffer.tail = (u16)((offlineBuffer.tail + 1) % dOFFLINE_BUFFER_CAPACITY);
        offlineBuffer.count++;
    }

    return result;
}

/**************************************
/** @brief Tenta enviar os itens guardados, do mais antigo para o mais novo.
* @param maxItems: maximo de itens enviados nesta chamada. Limita o tamanho da
*        rajada logo apos a volta da conexao.
* @retval Quantidade de itens enviados com sucesso (eOFFLINE_BUFFER_SEND_SENT)
*         nesta chamada. Zero se o Init nao foi chamado.
* @details Chama a funcao de envio item por item: _SENT e _DISCARD tiram o item
*          do buffer e seguem para o proximo; _RETRY_LATER (ou qualquer valor
*          desconhecido) mantem o item e encerra a chamada. Itens descartados
*          por _DISCARD nao entram na contagem retornada.
***************************************/
u16 OfflineBuffer_Flush(u16 maxItems)
{
    u16 sentCount = 0;
    bool keepGoing = true;
    offlineBufferSendResult_t sendResult;

    if(offlineBuffer.isInitialized == true)
    {
        while((offlineBuffer.count > 0) && (keepGoing == true) && (sentCount < maxItems))
        {
            sendResult = offlineBuffer.functions.send(offlineBuffer.storage[offlineBuffer.head]);

            if(sendResult == eOFFLINE_BUFFER_SEND_SENT)
            {
                OfflineBuffer_Pop();
                sentCount++;
            }
            else if(sendResult == eOFFLINE_BUFFER_SEND_DISCARD)
            {
                OfflineBuffer_Pop();
            }
            else
            {
                keepGoing = false;
            }
        }
    }

    return sentCount;
}

/**************************************
/** @brief Informa quantos itens estao guardados.
* @param Nenhum.
* @retval Quantidade de itens no buffer.
***************************************/
u16 OfflineBuffer_GetCount(void)
{
    return offlineBuffer.count;
}

/**************************************
/** @brief Informa quantos itens foram descartados por buffer cheio e zera o
*         contador.
* @param Nenhum.
* @retval Itens descartados desde a ultima chamada (ou desde o Init).
***************************************/
u32 OfflineBuffer_TakeDroppedCount(void)
{
    u32 droppedCount = offlineBuffer.droppedCount;

    offlineBuffer.droppedCount = 0;

    return droppedCount;
}

/**************************************
* FUNCOES LOCAIS
***************************************/
/**************************************
/** @brief Remove o item mais antigo do buffer.
* @param Nenhum.
* @retval Nenhum.
***************************************/
static void OfflineBuffer_Pop(void)
{
    if(offlineBuffer.count > 0)
    {
        offlineBuffer.head = (u16)((offlineBuffer.head + 1) % dOFFLINE_BUFFER_CAPACITY);
        offlineBuffer.count--;
    }
}

/** @} DOXYGEN GROUP TAG END OF FILE */
