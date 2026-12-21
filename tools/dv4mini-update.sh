#!/usr/bin/env bash
# dv4mini-update.sh - Actualiza el firmware del DV4mini (DV4Mini-Multimode, UHF y VHF)
#
# Repositorio: https://github.com/hp3icc/DV4Mini-Multimode
# Instalación rápida:
#   wget https://raw.githubusercontent.com/hp3icc/DV4Mini-Multimode/main/tools/dv4mini-update.sh
#   chmod +x dv4mini-update.sh
#
# Detecta la arquitectura del equipo, descarga dv4flash y el firmware de la
# release elegida (por defecto la última), verifica los SHA256 y flashea.
#
# Banda automática: si el stick ya tiene este firmware, su versión dice si es
# VHF o UHF y el script elige la variante correcta. Con el firmware original
# o en el bootloader no se puede saber: indica --uhf o --vhf.
#
# Uso:
#   ./dv4mini-update.sh                  # última versión, banda automática
#   ./dv4mini-update.sh --uhf            # DV4mini de 70 cm (UHF, 431-471 MHz)
#   ./dv4mini-update.sh --vhf            # DV4mini de 2 m (VHF, 136-174 MHz)
#   ./dv4mini-update.sh --japan          # variante Japón (hasta 440 MHz)
#   ./dv4mini-update.sh --version v1.6.8 # una versión concreta
#   ./dv4mini-update.sh --stock          # volver al firmware original V01.77
#   ./dv4mini-update.sh --identify       # solo mostrar qué tiene el stick
#   ./dv4mini-update.sh -d /dev/ttyACM1  # indicar el puerto
#   ./dv4mini-update.sh -y               # sin pedir confirmación
#   ./dv4mini-update.sh --reinstall      # volver a flashear aunque ya tenga esa versión
#   ./dv4mini-update.sh --uhf --force    # forzar UHF aunque el stick tenga firmware VHF
#   ./dv4mini-update.sh --vhf --force    # forzar VHF aunque el stick tenga firmware UHF
#   ./dv4mini-update.sh --repo MW0MWZ/DV4Mini-Multimode   # otro repositorio
#   ./dv4mini-update.sh --stop "mmdvmhost" --start-after
#                                        # parar ese servicio antes y arrancarlo después
#
# Requisitos: bash, wget o curl, sha256sum (o shasum).

set -euo pipefail

REPO="${DV4_REPO:-hp3icc/DV4Mini-Multimode}"
STOCK_SHA256="80cb4f75122be862edef8e83615687e70874df33747ba27aef9538a9a13093bd"
WORKDIR="${DV4_WORKDIR:-${HOME:-/tmp}/dv4}"

VARIANT="auto"       # auto | normal (UHF) | vhf | japan | stock
VERSION="latest"
PORT=""
ASSUME_YES=0
ONLY_IDENTIFY=0
STOP_SERVICE=""
START_AFTER=0
FORCE=0
REINSTALL=0

log()  { printf '\033[1;32m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m!!\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31mERROR:\033[0m %s\n' "$*" >&2; exit 1; }

usage() { sed -n '2,34p' "$0" | sed 's/^# \{0,1\}//'; exit 0; }

# ---------------------------------------------------------------- argumentos
while [ $# -gt 0 ]; do
  case "$1" in
    --uhf)         VARIANT="normal" ;;
    --vhf)         VARIANT="vhf" ;;
    --japan)       VARIANT="japan" ;;
    --repo)        shift; REPO="${1:?falta el repositorio}" ;;
    --stock)       VARIANT="stock" ;;
    --version)     shift; VERSION="${1:?falta la versión}" ;;
    --identify)    ONLY_IDENTIFY=1 ;;
    -d|--port)     shift; PORT="${1:?falta el puerto}" ;;
    -y|--yes)      ASSUME_YES=1 ;;
    --stop)        shift; STOP_SERVICE="${1:?falta el servicio}" ;;
    --start-after) START_AFTER=1 ;;
    --force)       FORCE=1 ;;
    --reinstall)   REINSTALL=1 ;;
    -h|--help)     usage ;;
    *)             die "opción desconocida: $1 (usa --help)" ;;
  esac
  shift
done

GH="https://github.com/${REPO}"
STOCK_URL="https://raw.githubusercontent.com/${REPO}/main/stock-firmware/DV4mini_177.fw2"

# ---------------------------------------------------------------- utilidades
if command -v wget >/dev/null 2>&1; then
  fetch()      { wget -q -O "$2" "$1"; }
  latest_tag() { wget -q -S --max-redirect=0 -O /dev/null "${GH}/releases/latest" 2>&1 \
                 | sed -n 's#.*[Ll]ocation: .*/tag/\([^[:space:]]*\).*#\1#p' | tail -n1; }
elif command -v curl >/dev/null 2>&1; then
  fetch()      { curl -fsSL -o "$2" "$1"; }
  latest_tag() { curl -fsSI "${GH}/releases/latest" \
                 | sed -n 's#.*[Ll]ocation: .*/tag/\([^[:space:]]*\).*#\1#p' | tr -d '\r' | tail -n1; }
else
  die "se necesita wget o curl"
fi

sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1;   then shasum -a 256 "$1" | awk '{print $1}'
  else die "se necesita sha256sum o shasum"; fi
}

SUDO=""
if [ "$(id -u)" -ne 0 ]; then
  command -v sudo >/dev/null 2>&1 && SUDO="sudo" || warn "no eres root y no hay sudo; puede fallar el acceso al puerto"
fi

# ---------------------------------------------------------------- arquitectura
detect_arch() {
  local m bits
  m="$(uname -m)"
  bits="$(getconf LONG_BIT 2>/dev/null || echo 64)"
  case "$m" in
    x86_64|amd64)            echo "x86_64" ;;
    aarch64|arm64)
      # Kernel de 64 bits con sistema de 32 bits (p. ej. Pi-Star): usar armhf
      if [ "$bits" = "32" ]; then echo "armhf"; else echo "aarch64"; fi ;;
    armv6*|armv7*|armv8l|arm*) echo "armhf" ;;
    *) die "arquitectura no soportada: $m (dv4flash existe para x86_64, aarch64 y armhf)" ;;
  esac
}

ARCH="$(detect_arch)"
FLASHER="dv4flash-linux-${ARCH}"
log "Arquitectura detectada: $(uname -m) ($(getconf LONG_BIT 2>/dev/null || echo '?') bits) -> ${FLASHER}"

# ---------------------------------------------------------------- versión
if [ "$VERSION" = "latest" ]; then
  VERSION="$(latest_tag || true)"
  if [ -z "$VERSION" ]; then
    # Alternativa: deducir la versión de los nombres en SHA256SUMS de la última release
    fetch "${GH}/releases/latest/download/SHA256SUMS" /tmp/dv4-latest-sums 2>/dev/null || true
    VERSION="$(sed -n 's/.*dv4mini-multimode-\(v[0-9][0-9.]*\)\.fw2.*/\1/p' /tmp/dv4-latest-sums 2>/dev/null | head -n1)"
    rm -f /tmp/dv4-latest-sums
  fi
  [ -n "$VERSION" ] || die "no se encontró ninguna release en ${REPO}; usa --version vX.Y.Z o --repo MW0MWZ/DV4Mini-Multimode"
fi
log "Versión de la release: ${VERSION}"
BASE="${GH}/releases/download/${VERSION}"

mkdir -p "$WORKDIR"
cd "$WORKDIR"

# ---------------------------------------------------------------- descargas
log "Descargando SHA256SUMS y ${FLASHER}..."
fetch "${BASE}/SHA256SUMS" SHA256SUMS || die "no se pudo descargar SHA256SUMS de ${VERSION}"
fetch "${BASE}/${FLASHER}" "${FLASHER}.tmp" || die "no se pudo descargar ${FLASHER}"

check_sum() {   # archivo_local nombre_en_SHA256SUMS
  local want got
  want="$(awk -v f="$2" '$2==f || $2=="*"f {print $1}' SHA256SUMS | head -n1)"
  [ -n "$want" ] || die "$2 no aparece en SHA256SUMS"
  got="$(sha256_of "$1")"
  [ "$want" = "$got" ] || die "checksum incorrecto para $2"
}

check_sum "${FLASHER}.tmp" "${FLASHER}"
mv -f "${FLASHER}.tmp" "${FLASHER}"
chmod +x "${FLASHER}"

# Comprobar que el binario se ejecuta (p. ej. armhf en un sistema sin soporte de 32 bits)
rc=0
"./${FLASHER}" -h >/dev/null 2>&1 || rc=$?
if [ "$rc" -ge 126 ]; then
  die "${FLASHER} no se puede ejecutar en este equipo (código ${rc}). Revisa la arquitectura."
fi


# ---------------------------------------------------------------- flasheo
ARGS=()
[ -n "$PORT" ] && ARGS+=(-d "$PORT")

log "Estado actual del stick:"
CURRENT="$($SUDO "./${FLASHER}" ${ARGS[@]+"${ARGS[@]}"} identify 2>&1)" || { echo "$CURRENT"; die "no se encontró el DV4mini (¿está conectado? ¿lo está usando MMDVMHost?)"; }
echo "$CURRENT"

# Banda que indica el firmware actual: vhf, uhf o vacío si no se sabe
STICK_BAND=""
if grep -q "MMDVM firmware" <<<"$CURRENT"; then
  if grep -q " VHF " <<<"$CURRENT"; then STICK_BAND="vhf"
  elif grep -q " Japan " <<<"$CURRENT"; then STICK_BAND="japan"
  else STICK_BAND="uhf"; fi
fi
case "$STICK_BAND" in
  vhf) log "Banda detectada por el firmware actual: VHF (2 m)" ;;
  uhf) log "Banda detectada por el firmware actual: UHF (70 cm)" ;;
  japan) log "Banda detectada por el firmware actual: UHF (70 cm), variante Japón" ;;
  *)   log "Banda: no se puede detectar (firmware original o bootloader)" ;;
esac

if [ "$ONLY_IDENTIFY" -eq 1 ]; then exit 0; fi

# Elegir la variante
if [ "$VARIANT" = "auto" ]; then
  case "$STICK_BAND" in
    vhf) VARIANT="vhf" ;;
    uhf) VARIANT="normal" ;;
    japan) VARIANT="japan" ;;
    *)   die "no se puede saber si este DV4mini es UHF o VHF. Vuelve a ejecutar con --uhf (70 cm) o --vhf (2 m)." ;;
  esac
fi

# Comprobación de banda: lo elegido debe coincidir con el firmware actual
if [ "$VARIANT" != "stock" ] && [ -n "$STICK_BAND" ] && [ "$FORCE" -eq 0 ]; then
  if [ "$STICK_BAND" = "vhf" ] && [ "$VARIANT" != "vhf" ]; then
    die "el stick tiene firmware VHF y elegiste UHF. Si de verdad es un DV4mini de 70 cm usa --uhf --force."
  fi
  if [ "$STICK_BAND" != "vhf" ] && [ "$VARIANT" = "vhf" ]; then
    die "el stick tiene firmware UHF y elegiste --vhf. Si de verdad es un DV4mini de 2 m usa --vhf --force."
  fi
fi

# ¿Ya tiene esta versión y esta banda? Entonces no hay nada que hacer
if [ "$VARIANT" != "stock" ] && [ "$REINSTALL" -eq 0 ] && [ "$FORCE" -eq 0 ]; then
  WANT_BAND="uhf"
  [ "$VARIANT" = "vhf" ] && WANT_BAND="vhf"
  [ "$VARIANT" = "japan" ] && WANT_BAND="japan"
  if [ "$STICK_BAND" = "$WANT_BAND" ] && grep -q "MMDVM_HS-${VERSION} " <<<"$CURRENT"; then
    log "El stick ya tiene ${VERSION} (${WANT_BAND}). No se flashea nada."
    log "Para volver a flashearlo igualmente usa --reinstall."
    exit 0
  fi
fi

# ---------------------------------------------------------------- firmware
if [ "$VARIANT" = "stock" ]; then
  FW="DV4mini_177.fw2"
  log "Descargando firmware original ${FW}..."
  fetch "$STOCK_URL" "${FW}.tmp" || die "no se pudo descargar ${FW}"
  [ "$(sha256_of "${FW}.tmp")" = "$STOCK_SHA256" ] || die "checksum incorrecto para ${FW}"
  mv -f "${FW}.tmp" "$FW"
else
  case "$VARIANT" in
    japan) FW="dv4mini-multimode-${VERSION}-japan.fw2" ;;
    vhf)   FW="dv4mini-multimode-${VERSION}-vhf.fw2" ;;
    *)     FW="dv4mini-multimode-${VERSION}.fw2" ;;
  esac
  log "Descargando firmware ${FW}..."
  fetch "${BASE}/${FW}" "${FW}.tmp" || die "no se pudo descargar ${FW}"
  check_sum "${FW}.tmp" "$FW"
  mv -f "${FW}.tmp" "$FW"
fi
log "Descargas verificadas en ${WORKDIR}"

if [ -n "$STOP_SERVICE" ]; then
  log "Deteniendo servicio ${STOP_SERVICE}..."
  $SUDO systemctl stop "$STOP_SERVICE" 2>/dev/null \
    || $SUDO service "$STOP_SERVICE" stop 2>/dev/null \
    || $SUDO pkill -x "$STOP_SERVICE" 2>/dev/null \
    || warn "no se pudo detener ${STOP_SERVICE}"
  sleep 2
fi

# Aviso si algo tiene el puerto abierto
DEV="${PORT:-/dev/ttyACM0}"
if command -v fuser >/dev/null 2>&1 && [ -e "$DEV" ] && $SUDO fuser "$DEV" >/dev/null 2>&1; then
  warn "${DEV} está en uso por otro proceso (¿MMDVMHost?). Detenlo antes de flashear o usa --stop."
  exit 1
fi

FLASH_ARGS=(${ARGS[@]+"${ARGS[@]}"})
[ "$ASSUME_YES" -eq 1 ] && FLASH_ARGS+=(-y)

case "$VARIANT" in
  vhf)   log "AVISO: firmware VHF (2 m). Úsalo SOLO en un DV4mini de VHF." ;;
  stock) ;;
  *)     log "AVISO: firmware UHF (70 cm). En un DV4mini de VHF usa --vhf." ;;
esac
log "Flasheando ${FW}... (no desconectes el stick)"
$SUDO "./${FLASHER}" ${FLASH_ARGS[@]+"${FLASH_ARGS[@]}"} flash "$FW"

log "Verificando:"
sleep 2
$SUDO "./${FLASHER}" ${ARGS[@]+"${ARGS[@]}"} identify \
  || warn "no se pudo verificar; si estás en Docker, reinicia el contenedor para que vea el nuevo /dev/ttyACM*"

if [ -n "$STOP_SERVICE" ] && [ "$START_AFTER" -eq 1 ]; then
  log "Arrancando servicio ${STOP_SERVICE}..."
  $SUDO systemctl start "$STOP_SERVICE" 2>/dev/null \
    || $SUDO service "$STOP_SERVICE" start 2>/dev/null \
    || warn "arranca ${STOP_SERVICE} a mano"
fi

log "Listo."
