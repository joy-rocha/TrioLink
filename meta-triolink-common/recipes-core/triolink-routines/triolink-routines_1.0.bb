SUMMARY = "Rotinas de inicializacao do TrioLink"
DESCRIPTION = "Comando triolink-routine para registrar programas que iniciam em todo boot, e o script que os executa. Tambem inicia programas de LOGIN (so depois que o usuario digita usuario e senha). Quem chama as rotinas de boot (init script ou servico systemd) vem do triolink-routines_%.bbappend da layer do init."
LICENSE = "CLOSED"

SRC_URI = " \
    file://triolink-routines \
    file://triolink-routine \
    file://triolink-login-routines.sh \
"

S = "${WORKDIR}"

# --- Rotinas de LOGIN: iniciam so DEPOIS que alguem entra com usuario e senha ---
# Formato "NOME:CAMINHO", separadas por espaco. Apos reiniciar ou voltar a
# energia nada roda sozinho: o programa sobe quando o dono dele faz login (tty1
# ou ssh), em segundo plano, com o proprio usuario e a saida em ~/.triolink/NOME.log.
# Detalhes em files/triolink-login-routines.sh (instalado em /etc/profile.d/).
#
# O programa NAO precisa existir no build (o cascata e compilado na propria placa).
# "~/" vale como a pasta pessoal de quem logou (/home/<usuario>), entao o mesmo
# build serve para qualquer placa, seja qual for o nome do usuario criado no
# wizard de primeiro boot. O programa precisa ser do usuario que loga.
# Para mudar ou acrescentar, sobrescreva no local.conf:
#   TRIOLINK_LOGIN_ROUTINES = "cascata:~/gloriaa/cascata/build/cascata outra:~/outra"
TRIOLINK_LOGIN_ROUTINES ?= ""

# Nomes (da lista acima) que devem ESPERAR A REDE conectar antes de iniciar. Logo
# depois do boot o Wi-Fi ainda esta conectando; sem essa espera, programas que
# usam rede (ex.: MQTT) podem falhar. A espera e em segundo plano, nao trava o
# login, e passado TRIOLINK_WAIT_SECONDS o programa inicia mesmo assim.
TRIOLINK_LOGIN_WAIT_NETWORK ?= ""

# Tempo maximo de espera pela rede (vale para as rotinas de login e de boot).
TRIOLINK_WAIT_SECONDS ?= "90"

# Nomes (da lista de login) que devem REINICIAR o programa se ele terminar, ate
# alguem mandar parar. Util quando o programa depende de algo que pode demorar
# (ex.: broker MQTT em outro equipamento apos uma queda de energia geral).
TRIOLINK_LOGIN_RESTART ?= ""

# Segundos entre o termino do programa e o novo inicio (login e boot).
TRIOLINK_RESTART_SECONDS ?= "5"

# --- Rotinas de BOOT: iniciam no boot, antes de qualquer login (como root ou dono) ---
# Mesmo formato. Vazio por padrao.
TRIOLINK_ROUTINES ?= ""

# Nomes (da lista de boot acima) que devem esperar a rede antes de iniciar.
TRIOLINK_ROUTINES_WAIT_NETWORK ?= ""

# Nomes (da lista de boot acima) que devem reiniciar o programa se ele terminar.
TRIOLINK_ROUTINES_RESTART ?= ""

do_install() {
    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/triolink-routines ${D}${sbindir}/triolink-routines

    install -d ${D}${sysconfdir}/triolink/routines.d
    install -d ${D}${sysconfdir}/triolink/login.d

    # rotinas de boot (link em routines.d -> programa)
    for entry in ${TRIOLINK_ROUTINES}; do
        name="${entry%%:*}"
        target="${entry#*:}"
        if [ "$name" = "$entry" ] || [ -z "$name" ] || [ -z "$target" ]; then
            bbfatal "TRIOLINK_ROUTINES invalido: '$entry' (use NOME:CAMINHO)"
        fi
        ln -sf "$target" ${D}${sysconfdir}/triolink/routines.d/"$name"
    done

    # rotinas de login (link em login.d -> programa)
    for entry in ${TRIOLINK_LOGIN_ROUTINES}; do
        name="${entry%%:*}"
        target="${entry#*:}"
        if [ "$name" = "$entry" ] || [ -z "$name" ] || [ -z "$target" ]; then
            bbfatal "TRIOLINK_LOGIN_ROUTINES invalido: '$entry' (use NOME:CAMINHO)"
        fi
        ln -sf "$target" ${D}${sysconfdir}/triolink/login.d/"$name"
    done

    # rotinas de login que esperam a rede (arquivo oculto login.d/.NOME.wait)
    for name in ${TRIOLINK_LOGIN_WAIT_NETWORK}; do
        echo "${TRIOLINK_WAIT_SECONDS}" > ${D}${sysconfdir}/triolink/login.d/".$name.wait"
    done

    # rotinas de boot que esperam a rede (arquivo oculto routines.d/.NOME.wait)
    for name in ${TRIOLINK_ROUTINES_WAIT_NETWORK}; do
        echo "${TRIOLINK_WAIT_SECONDS}" > ${D}${sysconfdir}/triolink/routines.d/".$name.wait"
    done

    # rotinas que reiniciam o programa se ele terminar (arquivo oculto .NOME.restart)
    for name in ${TRIOLINK_LOGIN_RESTART}; do
        echo "${TRIOLINK_RESTART_SECONDS}" > ${D}${sysconfdir}/triolink/login.d/".$name.restart"
    done
    for name in ${TRIOLINK_ROUTINES_RESTART}; do
        echo "${TRIOLINK_RESTART_SECONDS}" > ${D}${sysconfdir}/triolink/routines.d/".$name.restart"
    done

    # lido pelo shell de login (/etc/profile) em todo login
    install -d ${D}${sysconfdir}/profile.d
    install -m 0644 ${WORKDIR}/triolink-login-routines.sh \
        ${D}${sysconfdir}/profile.d/triolink-login-routines.sh

    install -d ${D}${bindir}
    install -m 0755 ${WORKDIR}/triolink-routine ${D}${bindir}/triolink-routine
}

FILES:${PN} += "${sysconfdir}/triolink ${sysconfdir}/profile.d"