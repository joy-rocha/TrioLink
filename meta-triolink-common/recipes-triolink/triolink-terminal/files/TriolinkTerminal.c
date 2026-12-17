/*******************************************************************************************************/
/**
*   @file         TriolinkTerminal.c
*   @addtogroup   TriolinkTerminal
*   @brief        Terminal do TrioLink: shell em pseudo-terminal com painel lateral de arte ASCII.
*   @author       (preencher)
*   @details
*   \n <b>Ferramentas:</b>
*   - Linux (Yocto Scarthgap), GCC, Raspberry Pi 5.
*   \n <b>Dependencias:</b>
*   - AssertTypes.h;
*   - ncurses (desenho dos paineis);
*   - libvterm (emulacao do terminal);
*   - libutil (forkpty).
*   \n <b>Observacoes:</b>
*   - O shell roda em um pseudo-terminal (pty). A saida dele e interpretada pelo libvterm e
*     desenhada no painel da esquerda; o painel da direita mostra a arte ASCII e as mensagens;
*   - Tamanho minimo de tela para exibir a arte (bill-triolink.txt) inteira, sem cortes: 184 colunas
*     e 56 linhas (59 linhas se houver 2 mensagens no rodape). O painel da direita e limitado a
*     metade da tela e precisa de 92 colunas (90 da arte + 2 de borda), por isso 92 x 2 = 184.
*     Em telas menores a arte e centralizada e cortada igualmente nos quatro lados; abaixo de
*     dART_MIN_SCREEN_COLS (50 colunas) o painel da direita e ocultado;
*   - Os textos exibidos na tela estao sem acento de proposito: o console pode estar sem locale UTF-8;
*   - Tipos definidos pelo sistema ou pelas bibliotecas (size_t, ssize_t, pid_t, WINDOW, VTerm,
*     attr_t, etc.) foram mantidos, pois as funcoes externas exigem exatamente esses tipos.
*   @{
********************************************************************************************************/

/********************************************************************************************************
*   INCLUDES
********************************************************************************************************/

// Habilita as extensoes GNU/POSIX (getline, forkpty, etc). Deve vir antes de qualquer include.
#define _GNU_SOURCE

#include "AssertTypes.h"
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <ncurses.h>
#include <pty.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vterm.h>

/********************************************************************************************************
*   DEFINES LOCAIS (fixos, apenas auxiliar para calculos)
********************************************************************************************************/

/// Diretorio onde a receita instala os arquivos de dados do TrioLink
#define dDATA_DIR                       "/usr/share/triolink"

/// Arquivo com as mensagens exibidas no rodape do painel da direita
#define dMESSAGES_FILE                  dDATA_DIR "/triolink-messages.txt"

/// Arquivo com a arte ASCII exibida no painel da direita
#define dBILL_FILE                      dDATA_DIR "/bill-triolink.txt"

/// Quantidade maxima de linhas lidas de cada arquivo de texto
#define dMAX_ART_LINES                  100U        // [linhas]

/// Descritor de arquivo invalido (pty ainda nao aberto)
#define dINVALID_FD                     (-1)

/// PID invalido (shell ainda nao criado)
#define dINVALID_PID                    (-1)

/// Shell usado quando a variavel de ambiente SHELL nao esta definida
#define dDEFAULT_SHELL                  "/bin/sh"

/// Nome da variavel de ambiente que indica o shell do usuario
#define dENV_SHELL                      "SHELL"

/// Nome da variavel de ambiente que indica o tipo de terminal
#define dENV_TERM                       "TERM"

/// Tipo de terminal informado ao shell: o libvterm emula um terminal estilo xterm, nao o console linux
#define dTERM_VALUE                     "xterm"

/// Parametro overwrite do setenv (substitui o valor existente)
#define dENV_OVERWRITE                  1

/// Codigo de saida do processo filho quando o execl falha (convencao do shell: nao executavel)
#define dEXIT_EXEC_FAILED               127

/// Tempo maximo de espera do select no loop principal
#define dSELECT_TIMEOUT_US              20000       // [us]

/// Tamanho do buffer de leitura do pty
#define dREAD_BUFFER_SIZE               4096U       // [bytes]

/// Tempo de espera do getch (0 = nao bloqueante)
#define dGETCH_NO_WAIT                  0           // [ms]

/// Cursor visivel (parametro do curs_set)
#define dCURSOR_VISIBLE                 1

/// Parametro do box(): usa os caracteres de linha padrao do ncurses
#define dBOX_DEFAULT_CHAR               0

/// Espessura da borda do painel da direita em cada lado
#define dBORDER_THICKNESS               1           // [colunas ou linhas]

/// Quantidade de lados com borda no sentido horizontal (esquerda e direita)
#define dBORDER_SIDES                   2

/// Colunas ocupadas pelas bordas do painel da direita
#define dART_BORDER_COLS                (dBORDER_SIDES * dBORDER_THICKNESS)     // [colunas]

/// Divisor usado para centralizar conteudo (a sobra e dividida entre os dois lados)
#define dCENTER_DIVISOR                 2

/// Titulo exibido no topo do painel da direita
#define dART_TITLE                      "TRIOLINK"

/// Linha do titulo dentro do painel
#define dART_TITLE_ROW                  1           // [linha]

/// Recuo do titulo em relacao a borda esquerda
#define dART_TITLE_PADDING              1           // [colunas]

/// Altura da tela (exclusiva) acima da qual o titulo e exibido
#define dART_TITLE_MIN_ROWS             6           // [linhas]

/// Altura da tela (exclusiva) acima da qual as mensagens sao exibidas
#define dART_MESSAGES_MIN_ROWS          8           // [linhas]

/// Quantidade maxima de mensagens exibidas no rodape
#define dART_MAX_MESSAGE_LINES          2           // [linhas]

/// Linhas em branco entre a arte e as mensagens
#define dART_MESSAGES_GAP               1           // [linhas]

/// Primeira linha da area da arte (abaixo do titulo)
#define dART_TOP_ROW                    3           // [linha]

/// Largura e altura minimas do painel para que a arte seja desenhada
#define dART_MIN_DRAW_SIZE              3           // [colunas ou linhas]

/// Largura minima do painel da direita
#define dART_MIN_WIDTH                  24          // [colunas]

/// Largura preferida do painel: largura da tela dividida por este valor
#define dART_WIDTH_DIVISOR              3

/// Largura maxima do painel: largura da tela dividida por este valor
#define dART_MAX_WIDTH_DIVISOR          2

/// Largura de tela abaixo da qual o painel da direita e ocultado
#define dART_MIN_SCREEN_COLS            50          // [colunas]

/// Tamanho minimo da janela do shell
#define dMIN_SHELL_SIZE                 1           // [colunas ou linhas]

/// Quantidade de cores basicas do terminal (indices 0 a 7)
#define dNUMBER_OF_COLORS               8

/// Cor padrao do terminal (nenhuma cor definida pelo programa)
#define dDEFAULT_COLOR                  (-1)

/// Deslocamento para indexar a tabela de pares: soma 1 para acomodar a cor padrao (-1)
#define dPAIR_INDEX_OFFSET              1

/// Tamanho de cada dimensao da tabela de pares de cores
#define dPAIR_TABLE_SIZE                (dNUMBER_OF_COLORS + dPAIR_INDEX_OFFSET)

/// Primeiro numero de par de cores livre (o par 0 e o padrao do ncurses)
#define dFIRST_COLOR_PAIR               1

/// Primeiro indice da paleta de 256 cores que pertence ao cubo 6x6x6
#define dANSI_CUBE_FIRST                16

/// Quantidade de niveis de cada componente (vermelho, verde e azul) do cubo 6x6x6
#define dANSI_CUBE_LEVELS               6

/// Passo do componente vermelho no indice do cubo (6 x 6)
#define dANSI_CUBE_RED_STEP             (dANSI_CUBE_LEVELS * dANSI_CUBE_LEVELS)

/// Nivel do cubo acima do qual o componente e considerado ligado (metade superior)
#define dANSI_CUBE_ON_LEVEL             2

/// Primeiro indice da escala de cinza da paleta de 256 cores
#define dANSI_GRAY_FIRST                232

/// Primeiro indice da escala de cinza tratado como tom claro (branco)
#define dANSI_GRAY_LIGHT_FIRST          244

/// Valor de componente RGB (0 a 255) acima do qual o componente e considerado ligado
#define dRGB_ON_LEVEL                   127

/// Valor que o libvterm coloca na celula que e a segunda metade de um caractere largo
#define dWIDE_CHAR_CONTINUATION         dMAX_U32

/// Largura de um caractere largo
#define dWIDE_CHAR_WIDTH                2           // [colunas]

/// Menor code point que precisa de mais de 1 byte em UTF-8
#define dUTF8_1_BYTE_LIMIT              0x80U

/// Menor code point que precisa de mais de 2 bytes em UTF-8
#define dUTF8_2_BYTE_LIMIT              0x800U

/// Menor code point que precisa de mais de 3 bytes em UTF-8
#define dUTF8_3_BYTE_LIMIT              0x10000U

/// Marcador do primeiro byte de uma sequencia UTF-8 de 2 bytes (110xxxxx)
#define dUTF8_2_BYTE_PREFIX             0xC0U

/// Marcador do primeiro byte de uma sequencia UTF-8 de 3 bytes (1110xxxx)
#define dUTF8_3_BYTE_PREFIX             0xE0U

/// Marcador do primeiro byte de uma sequencia UTF-8 de 4 bytes (11110xxx)
#define dUTF8_4_BYTE_PREFIX             0xF0U

/// Marcador dos bytes de continuacao de uma sequencia UTF-8 (10xxxxxx)
#define dUTF8_CONT_PREFIX               0x80U

/// Mascara dos 6 bits uteis de um byte de continuacao UTF-8
#define dUTF8_CONT_MASK                 0x3FU

/// Deslocamento para obter o segundo grupo de 6 bits do code point
#define dUTF8_SHIFT_1                   6U

/// Deslocamento para obter o terceiro grupo de 6 bits do code point
#define dUTF8_SHIFT_2                   12U

/// Deslocamento para obter o quarto grupo de 6 bits do code point
#define dUTF8_SHIFT_3                   18U

/// Tamanho em bytes de uma sequencia UTF-8 de 2 bytes
#define dUTF8_2_BYTE_SIZE               2U

/// Tamanho em bytes de uma sequencia UTF-8 de 3 bytes
#define dUTF8_3_BYTE_SIZE               3U

/// Tamanho em bytes de uma sequencia UTF-8 de 4 bytes
#define dUTF8_4_BYTE_SIZE               4U

/// Tamanho do buffer de 1 caractere UTF-8 (maior sequencia + terminador)
#define dUTF8_BUFFER_SIZE               (dUTF8_4_BYTE_SIZE + 1U)

/// Caractere ESC (27), inicio das sequencias das teclas especiais
#define dASCII_ESC                      "\033"

/// Caractere DEL (127), enviado pela tecla Backspace
#define dASCII_DEL                      "\177"

/// Caractere CR (13), enviado pela tecla Enter
#define dASCII_CR                       "\r"

/// Quantidade de entradas da tabela de teclas especiais
#define dNUMBER_OF_KEY_MAPS             (sizeof(keyMap) / sizeof(keyMap[0]))

/********************************************************************************************************
*   CONSTANTES
********************************************************************************************************/

/// Teclas especiais traduzidas para sequencias de terminal estilo xterm
static const struct
{
    /// Codigo da tecla (KEY_xxx do ncurses)
    s32 key;
    /// Sequencia de bytes enviada ao shell
    const char *sequence;
} keyMap[] =
{
    {KEY_UP,        dASCII_ESC "[A"},
    {KEY_DOWN,      dASCII_ESC "[B"},
    {KEY_RIGHT,     dASCII_ESC "[C"},
    {KEY_LEFT,      dASCII_ESC "[D"},
    {KEY_HOME,      dASCII_ESC "[H"},
    {KEY_END,       dASCII_ESC "[F"},
    {KEY_DC,        dASCII_ESC "[3~"},
    {KEY_BACKSPACE, dASCII_DEL},
    {KEY_IC,        dASCII_ESC "[2~"},
    {KEY_PPAGE,     dASCII_ESC "[5~"},
    {KEY_NPAGE,     dASCII_ESC "[6~"},
    {KEY_BTAB,      dASCII_ESC "[Z"},
    // Enter envia CR (13), como um teclado real. O ICRNL do pty converte para os shells e o
    // nano consegue distinguir de Ctrl+J (10).
    {KEY_ENTER,     dASCII_CR}
};

/********************************************************************************************************
*   ESTRUTURAS DE DADOS LOCAIS
********************************************************************************************************/

/// Variaveis internas do terminal
static struct
{
    /// Flags ligadas pelos handlers de sinal e tratadas no loop principal.
    /// Usa sig_atomic_t (e nao bool) por ser o unico tipo com acesso atomico garantido em handler.
    struct
    {
        /// Terminal redimensionado (SIGWINCH ou KEY_RESIZE): dTRUE ou dFALSE
        volatile sig_atomic_t resizePending;
        /// Shell terminou (SIGCHLD): dTRUE ou dFALSE
        volatile sig_atomic_t childPending;
    } signals;

    /// Ligacao com o shell filho atraves do pseudo-terminal
    struct
    {
        /// Descritor do lado master do pty
        s32 masterFd;
        /// PID do processo do shell
        pid_t childPid;
        /// Ultimo status retornado pelo waitpid
        s32 status;
    } pty;

    /// Emulador de terminal (libvterm)
    struct
    {
        /// Instancia do emulador
        VTerm *vt;
        /// Tela virtual do emulador
        VTermScreen *screen;
    } vterm;

    /// Janelas do ncurses e suas dimensoes
    struct
    {
        /// Janela do shell (esquerda)
        WINDOW *shellWin;
        /// Janela da arte (direita)
        WINDOW *artWin;
        /// Linhas da tela
        s32 rows;
        /// Colunas da tela
        s32 cols;
        /// Linhas da janela do shell
        s32 shellRows;
        /// Colunas da janela do shell
        s32 shellCols;
        /// Coluna onde comeca o painel da direita
        s32 artX;
        /// Largura do painel da direita (0 = oculto)
        s32 artWidth;
    } ui;

    /// Arte ASCII e a area util dela depois de aparar as margens (ver PrepareArt)
    struct
    {
        /// Linhas lidas do arquivo
        char *lines[dMAX_ART_LINES];
        /// Quantidade de linhas lidas
        size_t count;
        /// Primeira linha com conteudo
        size_t first;
        /// Uma depois da ultima linha com conteudo
        size_t last;
        /// Recuo comum a todas as linhas
        size_t indent;
        /// Largura real da arte, sem o recuo
        size_t cols;
    } art;

    /// Mensagens exibidas no rodape do painel da direita
    struct
    {
        /// Linhas lidas do arquivo
        char *lines[dMAX_ART_LINES];
        /// Quantidade de linhas lidas
        size_t count;
    } messages;

    /// Pares de cores do ncurses ja criados
    struct
    {
        /// Numero do par para cada combinacao [fg + 1][bg + 1] (0 = ainda nao criado)
        s16 pairTable[dPAIR_TABLE_SIZE][dPAIR_TABLE_SIZE];
        /// Proximo numero de par livre
        s16 nextPair;
    } colors;
} triolinkTerminal =
{
    .pty =
    {
        .masterFd = dINVALID_FD,
        .childPid = dINVALID_PID
    },
    .colors =
    {
        .nextPair = dFIRST_COLOR_PAIR
    }
};

/********************************************************************************************************
*   PROTOTIPOS LOCAIS
********************************************************************************************************/

static void TriolinkTerminal_HandleWinch(s32 sig);
static void TriolinkTerminal_HandleChld(s32 sig);
static size_t TriolinkTerminal_ReadLines(const char *path, char **out, size_t maxLines);
static void TriolinkTerminal_FreeLines(char **lines, size_t count);
static bool TriolinkTerminal_LineIsBlank(const char *text);
static void TriolinkTerminal_PrepareArt(void);
static void TriolinkTerminal_DrawArt(void);
static s16 TriolinkTerminal_BuildColor(bool red, bool green, bool blue);
static s16 TriolinkTerminal_MapColor(const VTermColor *color, bool *bright);
static s16 TriolinkTerminal_GetPair(s16 fg, s16 bg);
static size_t TriolinkTerminal_EncodeUtf8(u32 codePoint, char *out);
static s32 TriolinkTerminal_RenderCell(s32 y, s32 x);
static void TriolinkTerminal_RenderShell(void);
static void TriolinkTerminal_ResizeUi(void);
static bool TriolinkTerminal_LaunchShell(void);
static bool TriolinkTerminal_WriteToShell(const char *data, size_t size);
static void TriolinkTerminal_SendKey(s32 key);
static void TriolinkTerminal_InitCurses(void);
static void TriolinkTerminal_InstallSignals(void);
static bool TriolinkTerminal_InitVterm(void);
static bool TriolinkTerminal_PollShell(void);
static void TriolinkTerminal_PollKeyboard(void);
static bool TriolinkTerminal_CheckChild(void);
static void TriolinkTerminal_Shutdown(void);

/********************************************************************************************************
*   FUNCOES PUBLICAS
********************************************************************************************************/

/*******************************************************************************************************/
/** @brief Ponto de entrada do programa: prepara a interface, abre o shell e repassa teclado e tela.
*   @param Nenhum.
*   @retval Codigo de saida do shell (ou EXIT_FAILURE se a interface ou o shell nao puderam ser criados).
*   @details Sequencia: carrega a arte e as mensagens, inicia o ncurses, instala os handlers de sinal,
*            monta os paineis, cria o libvterm e abre o shell em um pty. Depois repete ate o shell
*            terminar: trata redimensionamento, le a saida do shell, le o teclado e verifica o filho.
********************************************************************************************************/
int main(void)
{
    bool running = true;
    s32 savedErrno;
    s32 exitCode = EXIT_SUCCESS;

    setlocale(LC_ALL, "");

    triolinkTerminal.art.count = TriolinkTerminal_ReadLines(dBILL_FILE, triolinkTerminal.art.lines,
                                                            dMAX_ART_LINES);
    triolinkTerminal.messages.count = TriolinkTerminal_ReadLines(dMESSAGES_FILE, triolinkTerminal.messages.lines,
                                                                 dMAX_ART_LINES);
    TriolinkTerminal_PrepareArt();

    TriolinkTerminal_InitCurses();
    TriolinkTerminal_InstallSignals();
    TriolinkTerminal_ResizeUi();

    if(TriolinkTerminal_InitVterm() == false)
    {
        TriolinkTerminal_Shutdown();
        fprintf(stderr, "triolink-terminal: falha ao criar libvterm.\n");
        return EXIT_FAILURE;
    }

    if(TriolinkTerminal_LaunchShell() == false)
    {
        // O Shutdown pode alterar o errno, entao ele e guardado antes
        savedErrno = errno;
        TriolinkTerminal_Shutdown();
        fprintf(stderr, "triolink-terminal: forkpty falhou: %s\n", strerror(savedErrno));
        return EXIT_FAILURE;
    }

    while(running == true)
    {
        if(triolinkTerminal.signals.resizePending == dTRUE)
        {
            triolinkTerminal.signals.resizePending = dFALSE;
            TriolinkTerminal_ResizeUi();
        }

        if(TriolinkTerminal_PollShell() == false)
        {
            running = false;
        }

        TriolinkTerminal_PollKeyboard();

        if(TriolinkTerminal_CheckChild() == false)
        {
            running = false;
        }
    }

    TriolinkTerminal_Shutdown();

    if(WIFEXITED(triolinkTerminal.pty.status) != 0)
    {
        exitCode = WEXITSTATUS(triolinkTerminal.pty.status);
    }

    return exitCode;
}

/********************************************************************************************************
*   FUNCOES LOCAIS
********************************************************************************************************/

/*******************************************************************************************************/
/** @brief Handler do SIGWINCH: apenas sinaliza que o terminal foi redimensionado.
*   @param sig: numero do sinal recebido (nao utilizado).
*   @retval Nenhum.
********************************************************************************************************/
static void TriolinkTerminal_HandleWinch(s32 sig)
{
    (void)sig;
    triolinkTerminal.signals.resizePending = dTRUE;
}

/*******************************************************************************************************/
/** @brief Handler do SIGCHLD: apenas sinaliza que o processo filho (shell) mudou de estado.
*   @param sig: numero do sinal recebido (nao utilizado).
*   @retval Nenhum.
********************************************************************************************************/
static void TriolinkTerminal_HandleChld(s32 sig)
{
    (void)sig;
    triolinkTerminal.signals.childPending = dTRUE;
}

/*******************************************************************************************************/
/** @brief Le um arquivo texto e guarda cada linha (sem o fim de linha) em memoria alocada.
*   @param path: caminho do arquivo;
*   @param out: vetor que recebe os ponteiros das linhas lidas;
*   @param maxLines: tamanho de out (maximo de linhas lidas).
*   @retval Quantidade de linhas lidas (0 se o arquivo nao existe).
*   @warning As linhas devem ser liberadas com TriolinkTerminal_FreeLines.
********************************************************************************************************/
static size_t TriolinkTerminal_ReadLines(const char *path, char **out, size_t maxLines)
{
    FILE *fp = fopen(path, "r");
    char *line = dNULL;
    size_t capacity = 0;
    size_t count = 0;
    ssize_t len;

    if(fp == dNULL)
    {
        return 0;
    }

    while(count < maxLines)
    {
        len = getline(&line, &capacity, fp);

        if(len < 0)
        {
            break;
        }

        // Remove o fim de linha (LF e/ou CR)
        while((len > 0) && ((line[len - 1] == '\n') || (line[len - 1] == '\r')))
        {
            len--;
            line[len] = '\0';
        }

        out[count] = strdup(line);

        if(out[count] == dNULL)
        {
            break;
        }

        count++;
    }

    free(line);
    fclose(fp);

    return count;
}

/*******************************************************************************************************/
/** @brief Libera as linhas alocadas pelo TriolinkTerminal_ReadLines.
*   @param lines: vetor de linhas;
*   @param count: quantidade de linhas validas no vetor.
*   @retval Nenhum.
********************************************************************************************************/
static void TriolinkTerminal_FreeLines(char **lines, size_t count)
{
    size_t i;

    for(i = 0; i < count; i++)
    {
        free(lines[i]);
    }
}

/*******************************************************************************************************/
/** @brief Verifica se uma linha contem apenas espacos e tabs (ou esta vazia).
*   @param text: linha a ser verificada.
*   @retval true se a linha esta em branco; false caso contrario.
********************************************************************************************************/
static bool TriolinkTerminal_LineIsBlank(const char *text)
{
    return (text[strspn(text, " \t")] == '\0');
}

/*******************************************************************************************************/
/** @brief Apara a arte: remove linhas em branco do comeco e do fim, espacos do fim de cada linha e o
*          recuo comum a esquerda.
*   @param Nenhum.
*   @retval Nenhum.
*   @details Assim a arte ocupa so o espaco que realmente precisa. No bill-triolink.txt atual a linha
*            mais larga tem 94 colunas e ha 4 colunas de recuo comum, entao depois de aparado sobram
*            90 colunas e 52 linhas uteis. O resultado fica em art.first, art.last, art.indent e
*            art.cols.
********************************************************************************************************/
static void TriolinkTerminal_PrepareArt(void)
{
    size_t first = 0;
    size_t last = triolinkTerminal.art.count;
    size_t indent = SIZE_MAX;
    size_t width = 0;
    size_t i;
    size_t len;
    size_t lead;
    char *line;

    while((first < last) && (TriolinkTerminal_LineIsBlank(triolinkTerminal.art.lines[first]) == true))
    {
        first++;
    }

    while((last > first) && (TriolinkTerminal_LineIsBlank(triolinkTerminal.art.lines[last - 1]) == true))
    {
        last--;
    }

    for(i = first; i < last; i++)
    {
        line = triolinkTerminal.art.lines[i];
        len = strlen(line);

        // Remove espacos e tabs do fim da linha
        while((len > 0) && ((line[len - 1] == ' ') || (line[len - 1] == '\t')))
        {
            len--;
            line[len] = '\0';
        }

        // Linhas vazias nao entram no calculo do recuo nem da largura
        if(len > 0)
        {
            lead = strspn(line, " ");

            if(lead < indent)
            {
                indent = lead;
            }

            if(len > width)
            {
                width = len;
            }
        }
    }

    // Nenhuma linha com conteudo: sem recuo
    if(indent == SIZE_MAX)
    {
        indent = 0;
    }

    triolinkTerminal.art.first = first;
    triolinkTerminal.art.last = last;
    triolinkTerminal.art.indent = indent;

    if(width > indent)
    {
        triolinkTerminal.art.cols = width - indent;
    }
    else
    {
        triolinkTerminal.art.cols = 0;
    }
}

/*******************************************************************************************************/
/** @brief Desenha o painel da direita: borda, titulo, arte centralizada e mensagens no rodape.
*   @param Nenhum.
*   @retval Nenhum.
*   @details A arte e centralizada na area livre; se nao couber, e cortada igualmente dos dois lados
*            (na horizontal) ou em cima e embaixo (na vertical). As mensagens ficam coladas no
*            rodape e a arte nunca passa por cima delas.
********************************************************************************************************/
static void TriolinkTerminal_DrawArt(void)
{
    WINDOW *win = triolinkTerminal.ui.artWin;
    s32 rows = triolinkTerminal.ui.rows;
    s32 innerWidth;
    s32 messageLines = 0;
    s32 gap = 0;
    s32 availHeight;
    s32 artHeight;
    s32 skipY = 0;
    s32 padY = 0;
    s32 skipX = 0;
    s32 padX = 0;
    s32 drawWidth;
    s32 row;
    s32 i;
    s32 messageLen;
    s32 messageX;
    const char *line;
    size_t len;
    size_t start;
    size_t count;

    if((win == dNULL) || (triolinkTerminal.ui.artWidth < dART_MIN_DRAW_SIZE) || (rows < dART_MIN_DRAW_SIZE))
    {
        return;
    }

    werase(win);
    box(win, dBOX_DEFAULT_CHAR, dBOX_DEFAULT_CHAR);

    // Colunas uteis dentro da borda
    innerWidth = triolinkTerminal.ui.artWidth - dART_BORDER_COLS;

    // Titulo
    if(rows > dART_TITLE_MIN_ROWS)
    {
        wattron(win, A_BOLD);
        mvwaddnstr(win, dART_TITLE_ROW, dBORDER_THICKNESS + dART_TITLE_PADDING, dART_TITLE,
                   innerWidth - dART_TITLE_PADDING);
        wattroff(win, A_BOLD);
    }

    // Mensagens ficam coladas no rodape; a arte nunca passa por cima delas
    if((triolinkTerminal.messages.count > 0) && (rows > dART_MESSAGES_MIN_ROWS))
    {
        if(triolinkTerminal.messages.count > (size_t)dART_MAX_MESSAGE_LINES)
        {
            messageLines = dART_MAX_MESSAGE_LINES;
        }
        else
        {
            messageLines = (s32)triolinkTerminal.messages.count;
        }

        gap = dART_MESSAGES_GAP;
    }

    // Area da arte: da linha dART_TOP_ROW (abaixo do titulo) ate antes das mensagens
    availHeight = rows - dBORDER_THICKNESS - messageLines - gap - dART_TOP_ROW;
    artHeight = (s32)(triolinkTerminal.art.last - triolinkTerminal.art.first);

    if((availHeight > 0) && (artHeight > 0) && (triolinkTerminal.art.cols > 0))
    {
        // Vertical: se couber, centraliza; se nao, corta igual em cima e embaixo
        if(artHeight > availHeight)
        {
            skipY = (artHeight - availHeight) / dCENTER_DIVISOR;
        }
        else
        {
            padY = (availHeight - artHeight) / dCENTER_DIVISOR;
        }

        // Horizontal: se couber, centraliza; se nao, corta igual dos dois lados
        drawWidth = (s32)triolinkTerminal.art.cols;

        if(drawWidth > innerWidth)
        {
            skipX = (drawWidth - innerWidth) / dCENTER_DIVISOR;
            drawWidth = innerWidth;
        }
        else
        {
            padX = (innerWidth - drawWidth) / dCENTER_DIVISOR;
        }

        for(row = 0; (row < availHeight) && (row < (artHeight - skipY)); row++)
        {
            line = triolinkTerminal.art.lines[triolinkTerminal.art.first + (size_t)(skipY + row)];
            len = strlen(line);
            start = triolinkTerminal.art.indent + (size_t)skipX;

            if(start < len)
            {
                count = len - start;

                if(count > (size_t)drawWidth)
                {
                    count = (size_t)drawWidth;
                }

                mvwaddnstr(win, dART_TOP_ROW + padY + row, dBORDER_THICKNESS + padX, &line[start], (s32)count);
            }
        }
    }

    for(i = 0; i < messageLines; i++)
    {
        messageLen = (s32)strlen(triolinkTerminal.messages.lines[i]);
        messageX = dBORDER_THICKNESS;

        // Centraliza a mensagem quando ela cabe na largura do painel
        if(messageLen < innerWidth)
        {
            messageX += (innerWidth - messageLen) / dCENTER_DIVISOR;
        }

        mvwaddnstr(win, rows - dBORDER_THICKNESS - messageLines + i, messageX,
                   triolinkTerminal.messages.lines[i], innerWidth);
    }

    wnoutrefresh(win);
}

/*******************************************************************************************************/
/** @brief Monta o numero de cor do ncurses a partir dos componentes ligados.
*   @param red: componente vermelho ligado;
*   @param green: componente verde ligado;
*   @param blue: componente azul ligado.
*   @retval Cor de 0 a 7 (COLOR_BLACK a COLOR_WHITE).
********************************************************************************************************/
static s16 TriolinkTerminal_BuildColor(bool red, bool green, bool blue)
{
    s32 color = 0;

    // ncurses e o padrao ANSI usam os mesmos valores: 1 = vermelho, 2 = verde, 4 = azul
    if(blue == true)
    {
        color |= COLOR_BLUE;
    }

    if(green == true)
    {
        color |= COLOR_GREEN;
    }

    if(red == true)
    {
        color |= COLOR_RED;
    }

    return (s16)color;
}

/*******************************************************************************************************/
/** @brief Converte uma cor do libvterm para uma das 8 cores basicas do ncurses.
*   @param color: cor do libvterm (padrao, indexada ou RGB);
*   @param bright: recebe true se a cor era da faixa "brilhante" (indices 8 a 15).
*   @retval Cor de 0 a 7, ou dDEFAULT_COLOR (-1) para a cor padrao do terminal.
*   @details Cores indexadas acima de 15 e RGB sao aproximadas para a cor basica mais proxima: cada
*            componente fica ligado ou desligado conforme esteja na metade superior da escala.
********************************************************************************************************/
static s16 TriolinkTerminal_MapColor(const VTermColor *color, bool *bright)
{
    s16 result;
    s32 idx;
    bool red;
    bool green;
    bool blue;

    *bright = false;

    if((VTERM_COLOR_IS_DEFAULT_FG(color) != 0) || (VTERM_COLOR_IS_DEFAULT_BG(color) != 0))
    {
        result = dDEFAULT_COLOR;
    }
    else if(VTERM_COLOR_IS_INDEXED(color) != 0)
    {
        idx = color->indexed.idx;

        if(idx < dNUMBER_OF_COLORS)
        {
            result = (s16)idx;
        }
        else if(idx < dANSI_CUBE_FIRST)
        {
            *bright = true;
            result = (s16)(idx - dNUMBER_OF_COLORS);
        }
        else if(idx >= dANSI_GRAY_FIRST)
        {
            // Escala de cinza: tons escuros viram preto e tons claros viram branco
            if(idx < dANSI_GRAY_LIGHT_FIRST)
            {
                result = COLOR_BLACK;
            }
            else
            {
                result = COLOR_WHITE;
            }
        }
        else
        {
            // Cubo 6x6x6: o indice e (36 * R) + (6 * G) + B, com cada nivel de 0 a 5
            idx -= dANSI_CUBE_FIRST;
            red = ((idx / dANSI_CUBE_RED_STEP) > dANSI_CUBE_ON_LEVEL);
            green = (((idx / dANSI_CUBE_LEVELS) % dANSI_CUBE_LEVELS) > dANSI_CUBE_ON_LEVEL);
            blue = ((idx % dANSI_CUBE_LEVELS) > dANSI_CUBE_ON_LEVEL);
            result = TriolinkTerminal_BuildColor(red, green, blue);
        }
    }
    else
    {
        // RGB
        red = (color->rgb.red > dRGB_ON_LEVEL);
        green = (color->rgb.green > dRGB_ON_LEVEL);
        blue = (color->rgb.blue > dRGB_ON_LEVEL);
        result = TriolinkTerminal_BuildColor(red, green, blue);
    }

    return result;
}

/*******************************************************************************************************/
/** @brief Retorna o par de cores do ncurses para uma combinacao de frente e fundo, criando o par
*          na primeira vez que ele e pedido.
*   @param fg: cor de frente (0 a 7, ou -1 para a padrao);
*   @param bg: cor de fundo (0 a 7, ou -1 para a padrao).
*   @retval Numero do par; 0 (par padrao) se o terminal nao tem cores, se as duas cores sao
*           padrao, se alguma cor e invalida ou se os pares acabaram.
********************************************************************************************************/
static s16 TriolinkTerminal_GetPair(s16 fg, s16 bg)
{
    s16 *slot;
    s16 pair = 0;

    if((has_colors() == true) && ((fg >= 0) || (bg >= 0)) && (fg < dNUMBER_OF_COLORS) && (bg < dNUMBER_OF_COLORS))
    {
        slot = &triolinkTerminal.colors.pairTable[fg + dPAIR_INDEX_OFFSET][bg + dPAIR_INDEX_OFFSET];

        if(*slot == 0)
        {
            if(triolinkTerminal.colors.nextPair < COLOR_PAIRS)
            {
                init_pair(triolinkTerminal.colors.nextPair, fg, bg);
                *slot = triolinkTerminal.colors.nextPair;
                triolinkTerminal.colors.nextPair++;
            }
        }

        pair = *slot;
    }

    return pair;
}

/*******************************************************************************************************/
/** @brief Converte um code point Unicode (a partir de dUTF8_1_BYTE_LIMIT) para uma string UTF-8.
*   @param codePoint: caractere Unicode, maior ou igual a dUTF8_1_BYTE_LIMIT;
*   @param out: buffer de pelo menos dUTF8_BUFFER_SIZE bytes que recebe a string terminada em zero.
*   @retval Quantidade de bytes da sequencia (2, 3 ou 4), sem contar o terminador.
********************************************************************************************************/
static size_t TriolinkTerminal_EncodeUtf8(u32 codePoint, char *out)
{
    size_t size;

    if(codePoint < dUTF8_2_BYTE_LIMIT)
    {
        out[0] = (char)(dUTF8_2_BYTE_PREFIX | (codePoint >> dUTF8_SHIFT_1));
        out[1] = (char)(dUTF8_CONT_PREFIX | (codePoint & dUTF8_CONT_MASK));
        size = dUTF8_2_BYTE_SIZE;
    }
    else if(codePoint < dUTF8_3_BYTE_LIMIT)
    {
        out[0] = (char)(dUTF8_3_BYTE_PREFIX | (codePoint >> dUTF8_SHIFT_2));
        out[1] = (char)(dUTF8_CONT_PREFIX | ((codePoint >> dUTF8_SHIFT_1) & dUTF8_CONT_MASK));
        out[2] = (char)(dUTF8_CONT_PREFIX | (codePoint & dUTF8_CONT_MASK));
        size = dUTF8_3_BYTE_SIZE;
    }
    else
    {
        out[0] = (char)(dUTF8_4_BYTE_PREFIX | (codePoint >> dUTF8_SHIFT_3));
        out[1] = (char)(dUTF8_CONT_PREFIX | ((codePoint >> dUTF8_SHIFT_2) & dUTF8_CONT_MASK));
        out[2] = (char)(dUTF8_CONT_PREFIX | ((codePoint >> dUTF8_SHIFT_1) & dUTF8_CONT_MASK));
        out[3] = (char)(dUTF8_CONT_PREFIX | (codePoint & dUTF8_CONT_MASK));
        size = dUTF8_4_BYTE_SIZE;
    }

    out[size] = '\0';

    return size;
}

/*******************************************************************************************************/
/** @brief Desenha na janela do shell uma celula da tela virtual do libvterm.
*   @param y: linha da celula;
*   @param x: coluna da celula.
*   @retval Quantidade de colunas extras ocupadas pela celula (1 para caractere largo, senao 0).
*   @details Celulas vazias so sao desenhadas se tiverem fundo colorido ou video inverso. A segunda
*            metade de um caractere largo nao e desenhada, pois ja foi coberta pela primeira.
********************************************************************************************************/
static s32 TriolinkTerminal_RenderCell(s32 y, s32 x)
{
    WINDOW *win = triolinkTerminal.ui.shellWin;
    VTermScreenCell cell;
    VTermPos pos;
    u32 codePoint;
    bool fgBright;
    bool bgBright;
    s16 fg;
    s16 bg;
    attr_t attr = A_NORMAL;
    char utf8[dUTF8_BUFFER_SIZE];

    memset(&cell, 0, sizeof(cell));
    pos.row = y;
    pos.col = x;

    if(vterm_screen_get_cell(triolinkTerminal.vterm.screen, pos, &cell) == 0)
    {
        return 0;
    }

    codePoint = cell.chars[0];

    // Segunda metade de um caractere largo
    if(codePoint == dWIDE_CHAR_CONTINUATION)
    {
        return 0;
    }

    // O brilho do fundo nao e utilizado
    fg = TriolinkTerminal_MapColor(&cell.fg, &fgBright);
    bg = TriolinkTerminal_MapColor(&cell.bg, &bgBright);

    if(cell.attrs.reverse != 0)
    {
        attr |= A_REVERSE;
    }

    if((cell.attrs.bold != 0) || (fgBright == true))
    {
        attr |= A_BOLD;
    }

    if(cell.attrs.underline != 0)
    {
        attr |= A_UNDERLINE;
    }

    // Celula vazia so precisa ser desenhada se tiver fundo ou video inverso
    if(codePoint == 0)
    {
        if(((attr & A_REVERSE) == 0) && (bg < 0))
        {
            return 0;
        }

        codePoint = ' ';
    }

    wattrset(win, attr | COLOR_PAIR(TriolinkTerminal_GetPair(fg, bg)));

    if(codePoint < dUTF8_1_BYTE_LIMIT)
    {
        mvwaddch(win, y, x, (chtype)codePoint);
    }
    else
    {
        TriolinkTerminal_EncodeUtf8(codePoint, utf8);
        mvwaddstr(win, y, x, utf8);
    }

    if(cell.width == dWIDE_CHAR_WIDTH)
    {
        return (dWIDE_CHAR_WIDTH - 1);
    }

    return 0;
}

/*******************************************************************************************************/
/** @brief Redesenha a janela do shell a partir da tela virtual do libvterm e posiciona o cursor.
*   @param Nenhum.
*   @retval Nenhum.
********************************************************************************************************/
static void TriolinkTerminal_RenderShell(void)
{
    s32 y;
    s32 x;
    VTermPos cursor;

    if((triolinkTerminal.vterm.screen == dNULL) || (triolinkTerminal.ui.shellWin == dNULL))
    {
        return;
    }

    werase(triolinkTerminal.ui.shellWin);

    for(y = 0; y < triolinkTerminal.ui.shellRows; y++)
    {
        for(x = 0; x < triolinkTerminal.ui.shellCols; x++)
        {
            // Caractere largo ocupa duas colunas: a segunda e pulada
            x += TriolinkTerminal_RenderCell(y, x);
        }
    }

    wattrset(triolinkTerminal.ui.shellWin, A_NORMAL);

    // Posiciona o cursor onde o programa (shell, nano) o deixou
    vterm_state_get_cursorpos(vterm_obtain_state(triolinkTerminal.vterm.vt), &cursor);

    if((cursor.row >= 0) && (cursor.row < triolinkTerminal.ui.shellRows) && (cursor.col >= 0) &&
       (cursor.col < triolinkTerminal.ui.shellCols))
    {
        wmove(triolinkTerminal.ui.shellWin, cursor.row, cursor.col);
    }

    wnoutrefresh(triolinkTerminal.ui.shellWin);
}

/*******************************************************************************************************/
/** @brief Recalcula o layout da tela: recria as janelas e avisa o libvterm e o shell do novo tamanho.
*   @param Nenhum.
*   @retval Nenhum.
*   @details O painel da direita tenta caber a arte inteira (mais as bordas), mas nunca passa de
*            metade da tela, para preservar a largura do shell. Em telas muito estreitas o painel
*            e ocultado. Por isso a arte so aparece inteira em telas de 184 x 56 ou maiores (ver cabecalho do
*            arquivo). Se a janela do shell nao puder ser criada, o programa termina.
********************************************************************************************************/
static void TriolinkTerminal_ResizeUi(void)
{
    s32 artWidth;
    struct winsize ws;

    endwin();
    refresh();
    clear();

    getmaxyx(stdscr, triolinkTerminal.ui.rows, triolinkTerminal.ui.cols);

    if(triolinkTerminal.ui.shellWin != dNULL)
    {
        delwin(triolinkTerminal.ui.shellWin);
        triolinkTerminal.ui.shellWin = dNULL;
    }

    if(triolinkTerminal.ui.artWin != dNULL)
    {
        delwin(triolinkTerminal.ui.artWin);
        triolinkTerminal.ui.artWin = dNULL;
    }

    artWidth = triolinkTerminal.ui.cols / dART_WIDTH_DIVISOR;

    if(artWidth < ((s32)triolinkTerminal.art.cols + dART_BORDER_COLS))
    {
        artWidth = (s32)triolinkTerminal.art.cols + dART_BORDER_COLS;
    }

    if(artWidth < dART_MIN_WIDTH)
    {
        artWidth = dART_MIN_WIDTH;
    }

    if(artWidth > (triolinkTerminal.ui.cols / dART_MAX_WIDTH_DIVISOR))
    {
        artWidth = triolinkTerminal.ui.cols / dART_MAX_WIDTH_DIVISOR;
    }

    // Tela estreita: esconde o painel da direita
    if(triolinkTerminal.ui.cols < dART_MIN_SCREEN_COLS)
    {
        artWidth = 0;
    }

    triolinkTerminal.ui.artWidth = artWidth;
    triolinkTerminal.ui.artX = triolinkTerminal.ui.cols - artWidth;
    triolinkTerminal.ui.shellRows = triolinkTerminal.ui.rows;

    if(artWidth > 0)
    {
        triolinkTerminal.ui.shellCols = triolinkTerminal.ui.artX;
    }
    else
    {
        triolinkTerminal.ui.shellCols = triolinkTerminal.ui.cols;
    }

    if(triolinkTerminal.ui.shellCols < dMIN_SHELL_SIZE)
    {
        triolinkTerminal.ui.shellCols = dMIN_SHELL_SIZE;
    }

    if(triolinkTerminal.ui.shellRows < dMIN_SHELL_SIZE)
    {
        triolinkTerminal.ui.shellRows = dMIN_SHELL_SIZE;
    }

    triolinkTerminal.ui.shellWin = newwin(triolinkTerminal.ui.shellRows, triolinkTerminal.ui.shellCols, 0, 0);

    if(triolinkTerminal.ui.shellWin == dNULL)
    {
        endwin();
        fprintf(stderr, "triolink-terminal: nao foi possivel criar painel.\n");
        exit(EXIT_FAILURE);
    }

    // Sem rolagem automatica: o libvterm ja controla o scroll e o RenderShell redesenha tudo celula a
    // celula. Com scrollok ligado, escrever no canto inferior direito (comum no nano) faz o ncurses
    // rolar a janela 1 linha sozinho e a tela inteira fica deslocada para cima.
    scrollok(triolinkTerminal.ui.shellWin, false);
    keypad(triolinkTerminal.ui.shellWin, true);

    if(artWidth > 0)
    {
        triolinkTerminal.ui.artWin = newwin(triolinkTerminal.ui.rows, artWidth, 0, triolinkTerminal.ui.artX);

        if(triolinkTerminal.ui.artWin != dNULL)
        {
            TriolinkTerminal_DrawArt();
        }
    }

    if(triolinkTerminal.vterm.vt != dNULL)
    {
        vterm_set_size(triolinkTerminal.vterm.vt, triolinkTerminal.ui.shellRows, triolinkTerminal.ui.shellCols);
        vterm_screen_flush_damage(triolinkTerminal.vterm.screen);
    }

    // Avisa o shell do novo tamanho
    if(triolinkTerminal.pty.masterFd != dINVALID_FD)
    {
        ws.ws_row = (u16)triolinkTerminal.ui.shellRows;
        ws.ws_col = (u16)triolinkTerminal.ui.shellCols;
        ws.ws_xpixel = 0;
        ws.ws_ypixel = 0;
        ioctl(triolinkTerminal.pty.masterFd, TIOCSWINSZ, &ws);

        if(triolinkTerminal.pty.childPid > 0)
        {
            kill(triolinkTerminal.pty.childPid, SIGWINCH);
        }
    }

    TriolinkTerminal_RenderShell();
    wnoutrefresh(stdscr);
    doupdate();
}

/*******************************************************************************************************/
/** @brief Cria o pty e executa o shell como processo filho.
*   @param Nenhum.
*   @retval true se o shell foi criado; false se o forkpty falhou (errno indica o motivo).
*   @details O shell usado e o da variavel SHELL (ou dDEFAULT_SHELL). O lado master do pty fica
*            nao bloqueante para o loop principal poder ler sem travar.
********************************************************************************************************/
static bool TriolinkTerminal_LaunchShell(void)
{
    struct winsize ws;
    const char *shell = getenv(dENV_SHELL);
    s32 flags;

    ws.ws_row = (u16)triolinkTerminal.ui.shellRows;
    ws.ws_col = (u16)triolinkTerminal.ui.shellCols;
    ws.ws_xpixel = 0;
    ws.ws_ypixel = 0;

    if((shell == dNULL) || (shell[0] == '\0'))
    {
        shell = dDEFAULT_SHELL;
    }

    triolinkTerminal.pty.childPid = forkpty(&triolinkTerminal.pty.masterFd, dNULL, dNULL, &ws);

    if(triolinkTerminal.pty.childPid < 0)
    {
        // Em caso de falha o descritor nao e valido
        triolinkTerminal.pty.masterFd = dINVALID_FD;
        return false;
    }

    // Processo filho: vira o shell
    if(triolinkTerminal.pty.childPid == 0)
    {
        setenv(dENV_TERM, dTERM_VALUE, dENV_OVERWRITE);
        execl(shell, shell, (char *)dNULL);
        perror("triolink-terminal: execl");
        _exit(dEXIT_EXEC_FAILED);
    }

    flags = fcntl(triolinkTerminal.pty.masterFd, F_GETFL);

    if(flags >= 0)
    {
        (void)fcntl(triolinkTerminal.pty.masterFd, F_SETFL, flags | O_NONBLOCK);
    }

    return true;
}

/*******************************************************************************************************/
/** @brief Escreve bytes no pty, ou seja, na entrada do shell.
*   @param data: bytes a enviar;
*   @param size: quantidade de bytes.
*   @retval true se todos os bytes foram escritos; false caso contrario (pty cheio ou fechado).
*   @details Em caso de falha os bytes sao descartados: o fim do shell e tratado no loop principal.
********************************************************************************************************/
static bool TriolinkTerminal_WriteToShell(const char *data, size_t size)
{
    ssize_t written = write(triolinkTerminal.pty.masterFd, data, size);

    return (written == (ssize_t)size);
}

/*******************************************************************************************************/
/** @brief Envia uma tecla do ncurses para o shell.
*   @param key: codigo retornado pelo getch.
*   @retval Nenhum.
*   @details Teclas especiais (setas, Home, Delete, etc) viram a sequencia da tabela keyMap. Demais
*            teclas validas (0 a 255, incluindo Ctrl+C e Ctrl+D, que o modo raw entrega sem
*            interpretar) sao enviadas como um unico byte. Outros codigos sao descartados.
********************************************************************************************************/
static void TriolinkTerminal_SendKey(s32 key)
{
    size_t i;
    char byte;

    for(i = 0; i < dNUMBER_OF_KEY_MAPS; i++)
    {
        if(keyMap[i].key == key)
        {
            TriolinkTerminal_WriteToShell(keyMap[i].sequence, strlen(keyMap[i].sequence));
            return;
        }
    }

    if((key >= 0) && (key <= dMAX_U8))
    {
        byte = (char)key;
        TriolinkTerminal_WriteToShell(&byte, sizeof(byte));
    }
}

/*******************************************************************************************************/
/** @brief Inicia o ncurses em modo raw, sem eco e com leitura de teclado nao bloqueante.
*   @param Nenhum.
*   @retval Nenhum.
********************************************************************************************************/
static void TriolinkTerminal_InitCurses(void)
{
    initscr();

    if(has_colors() == true)
    {
        start_color();
        use_default_colors();
    }

    raw();
    noecho();

    // Enter chega como CR (13) e nao como LF (10)
    nonl();
    keypad(stdscr, true);
    timeout(dGETCH_NO_WAIT);
    curs_set(dCURSOR_VISIBLE);
}

/*******************************************************************************************************/
/** @brief Instala os handlers dos sinais SIGWINCH (redimensionamento) e SIGCHLD (fim do shell).
*   @param Nenhum.
*   @retval Nenhum.
********************************************************************************************************/
static void TriolinkTerminal_InstallSignals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);

    sa.sa_handler = TriolinkTerminal_HandleWinch;
    sigaction(SIGWINCH, &sa, dNULL);

    sa.sa_handler = TriolinkTerminal_HandleChld;
    sigaction(SIGCHLD, &sa, dNULL);
}

/*******************************************************************************************************/
/** @brief Cria o emulador de terminal (libvterm) com o tamanho da janela do shell.
*   @param Nenhum.
*   @retval true se o emulador foi criado; false caso contrario.
********************************************************************************************************/
static bool TriolinkTerminal_InitVterm(void)
{
    triolinkTerminal.vterm.vt = vterm_new(triolinkTerminal.ui.shellRows, triolinkTerminal.ui.shellCols);

    if(triolinkTerminal.vterm.vt == dNULL)
    {
        return false;
    }

    vterm_set_utf8(triolinkTerminal.vterm.vt, true);
    triolinkTerminal.vterm.screen = vterm_obtain_screen(triolinkTerminal.vterm.vt);
    vterm_screen_reset(triolinkTerminal.vterm.screen, true);
    vterm_screen_flush_damage(triolinkTerminal.vterm.screen);

    return true;
}

/*******************************************************************************************************/
/** @brief Espera ate dSELECT_TIMEOUT_US por dados do shell e, se houver, atualiza a tela.
*   @param Nenhum.
*   @retval true para continuar; false se o pty foi fechado ou deu erro (o shell terminou).
*   @details Os dados lidos vao para o libvterm e ambos os paineis sao redesenhados. O shell e
*            desenhado por ultimo para o cursor ficar nele.
********************************************************************************************************/
static bool TriolinkTerminal_PollShell(void)
{
    fd_set readSet;
    struct timeval waitTime;
    u8 buffer[dREAD_BUFFER_SIZE];
    s32 ready;
    ssize_t bytesRead;
    bool keepRunning = true;

    waitTime.tv_sec = 0;
    waitTime.tv_usec = dSELECT_TIMEOUT_US;

    FD_ZERO(&readSet);
    FD_SET(triolinkTerminal.pty.masterFd, &readSet);

    ready = select(triolinkTerminal.pty.masterFd + 1, &readSet, dNULL, dNULL, &waitTime);

    if((ready > 0) && (FD_ISSET(triolinkTerminal.pty.masterFd, &readSet) != 0))
    {
        bytesRead = read(triolinkTerminal.pty.masterFd, buffer, sizeof(buffer));

        if(bytesRead > 0)
        {
            vterm_input_write(triolinkTerminal.vterm.vt, (const char *)buffer, (size_t)bytesRead);
            vterm_screen_flush_damage(triolinkTerminal.vterm.screen);

            if(triolinkTerminal.ui.artWin != dNULL)
            {
                TriolinkTerminal_DrawArt();
            }

            TriolinkTerminal_RenderShell();
            doupdate();
        }
        else if((bytesRead == 0) || ((errno != EAGAIN) && (errno != EWOULDBLOCK) && (errno != EINTR)))
        {
            keepRunning = false;
        }
    }

    return keepRunning;
}

/*******************************************************************************************************/
/** @brief Le todas as teclas pendentes e as repassa ao shell.
*   @param Nenhum.
*   @retval Nenhum.
*   @details KEY_RESIZE (gerada pelo ncurses) apenas pede o redimensionamento, tratado no loop principal.
********************************************************************************************************/
static void TriolinkTerminal_PollKeyboard(void)
{
    s32 key = getch();

    while(key != ERR)
    {
        if(key == KEY_RESIZE)
        {
            triolinkTerminal.signals.resizePending = dTRUE;
        }
        else
        {
            TriolinkTerminal_SendKey(key);
        }

        key = getch();
    }
}

/*******************************************************************************************************/
/** @brief Verifica se o shell terminou, quando o SIGCHLD foi sinalizado.
*   @param Nenhum.
*   @retval true se o shell continua rodando; false se ele terminou.
*   @details Quando o shell termina, o processo e recolhido (waitpid) e o PID e invalidado, para que
*            nenhuma outra parte do programa use um PID que o sistema pode reaproveitar.
********************************************************************************************************/
static bool TriolinkTerminal_CheckChild(void)
{
    pid_t result;
    bool keepRunning = true;

    if(triolinkTerminal.signals.childPending == dTRUE)
    {
        triolinkTerminal.signals.childPending = dFALSE;
        result = waitpid(triolinkTerminal.pty.childPid, &triolinkTerminal.pty.status, WNOHANG);

        if(result == triolinkTerminal.pty.childPid)
        {
            triolinkTerminal.pty.childPid = dINVALID_PID;
            keepRunning = false;
        }
    }

    return keepRunning;
}

/*******************************************************************************************************/
/** @brief Encerra o programa: finaliza o shell, fecha o pty, as janelas, o ncurses e libera a memoria.
*   @param Nenhum.
*   @retval Nenhum.
*   @details Se o shell ainda estiver rodando, recebe SIGHUP e e aguardado. Pode ser chamada em
*            qualquer etapa da inicializacao: cada recurso so e liberado se tiver sido criado.
********************************************************************************************************/
static void TriolinkTerminal_Shutdown(void)
{
    pid_t result;

    if(triolinkTerminal.pty.childPid > 0)
    {
        result = waitpid(triolinkTerminal.pty.childPid, &triolinkTerminal.pty.status, WNOHANG);

        if(result == 0)
        {
            kill(triolinkTerminal.pty.childPid, SIGHUP);
            (void)waitpid(triolinkTerminal.pty.childPid, &triolinkTerminal.pty.status, 0);
        }
    }

    if(triolinkTerminal.pty.masterFd != dINVALID_FD)
    {
        close(triolinkTerminal.pty.masterFd);
    }

    if(triolinkTerminal.ui.shellWin != dNULL)
    {
        delwin(triolinkTerminal.ui.shellWin);
    }

    if(triolinkTerminal.ui.artWin != dNULL)
    {
        delwin(triolinkTerminal.ui.artWin);
    }

    endwin();

    if(triolinkTerminal.vterm.vt != dNULL)
    {
        vterm_free(triolinkTerminal.vterm.vt);
    }

    TriolinkTerminal_FreeLines(triolinkTerminal.art.lines, triolinkTerminal.art.count);
    TriolinkTerminal_FreeLines(triolinkTerminal.messages.lines, triolinkTerminal.messages.count);
}

/** @} DOXYGEN GROUP TAG END OF FILE */
