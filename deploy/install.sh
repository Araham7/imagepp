#!/usr/bin/env bash
# imagepp one-line installer for a fresh Ubuntu 22.04 / 24.04 server (Oracle Cloud Always Free
# Ampere A1, any VPS, a Raspberry Pi with Ubuntu or Raspberry Pi OS, a Linux PC).
#
#   curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --domain img.example.com --email you@example.com
#   curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --ip-only
#   curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --local
#
# What it does: installs Docker (official repository), opens ports 80/443 in the firewall (Oracle's
# Ubuntu images block them with iptables REJECT rules), writes /opt/imagepp/.env with new random
# keys, downloads the compose files, pulls ghcr.io/araham7/imagepp, starts it and waits for /health.
#
# Running it again (or `sudo /opt/imagepp/update.sh`, or `--update`) upgrades: newest image and
# compose files, same .env, same keys, same data.
#
# Options:
#   --domain NAME     serve https://NAME (point its DNS A record at this server first)
#   --email ADDR      Let's Encrypt email (optional, recommended with --domain)
#   --ip-only         no domain: plain http://<server-ip> on port 80 (no HTTPS!)
#   --local           local PC / Raspberry Pi at home: http://localhost:4000, no Caddy, no firewall change
#   --lan             with --local: also reachable from other devices on your network
#   --update          upgrade an existing install, ask nothing
#   --dir PATH        install folder (default /opt/imagepp)
#   --image REF       image (default ghcr.io/araham7/imagepp:latest)
#   --ref GITREF      branch / tag to take the compose files from (default main)
#   --no-docker       do not install Docker (it is already there)
#   --dry-run         print what would happen, change nothing
#   -h, --help        this help
set -Eeuo pipefail

REPO_RAW="https://raw.githubusercontent.com/Araham7/imagepp"
DIR=/opt/imagepp
IMAGE=ghcr.io/araham7/imagepp:latest
REF=main
DOMAIN="" EMAIL="" MODE="" LAN=false UPDATE=false DRY=false INSTALL_DOCKER=true

say()  { printf '\033[1;32m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33mWARNING:\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31mERROR:\033[0m %s\n' "$*" >&2; exit 1; }
run()  { if $DRY; then printf '[dry-run] %s\n' "$*"; else "$@"; fi; }
usage() { sed -n '2,/^set -E/p' "${BASH_SOURCE[0]}" 2>/dev/null | sed '$d; s/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --domain)   DOMAIN=${2:-}; MODE=domain; shift 2 ;;
        --email)    EMAIL=${2:-}; shift 2 ;;
        --ip-only)  MODE=ip; shift ;;
        --local)    MODE=local; shift ;;
        --lan)      LAN=true; shift ;;
        --update)   UPDATE=true; shift ;;
        --dir)      DIR=${2:-}; shift 2 ;;
        --image)    IMAGE=${2:-}; shift 2 ;;
        --ref)      REF=${2:-}; shift 2 ;;
        --no-docker) INSTALL_DOCKER=false; shift ;;
        --dry-run)  DRY=true; shift ;;
        -h|--help)  usage; exit 0 ;;
        *) die "unknown option '$1' (see --help)" ;;
    esac
done

# questions go to the terminal even when the script itself arrives through a pipe
ask() { # ask VAR "question" [default]
    local answer=""
    if [[ -r /dev/tty ]] && { true </dev/tty; } 2>/dev/null; then
        read -r -p "$2${3:+ [$3]}: " answer </dev/tty || true
    fi
    printf -v "$1" '%s' "${answer:-${3:-}}"
}

[[ $EUID -eq 0 ]] || $DRY || die "run as root: curl ... | sudo bash -s -- [options]"
command -v apt-get >/dev/null || die "this installer needs Ubuntu / Debian (apt-get). Elsewhere use Docker Desktop: docs/deploy/local.md"

# a git checkout (deploy/ next to this script, not the install folder): use its files instead of downloading
HERE=""
if [[ -n "${BASH_SOURCE[0]:-}" && -f "${BASH_SOURCE[0]}" ]]; then
    HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
    [[ "$HERE" != "$(cd "$DIR" 2>/dev/null && pwd)" && -f "$HERE/docker-compose.yml" && -f "$HERE/../CMakeLists.txt" ]] || HERE=""
fi

ENV_FILE="$DIR/.env"
EXISTING=false
[[ -f "$ENV_FILE" ]] && EXISTING=true
$UPDATE && ! $EXISTING && die "--update: no install found in $DIR (no .env)"

# ---------------------------------------------------------------- mode (new installs only)
if ! $EXISTING; then
    if [[ -z "$MODE" ]]; then
        echo "How will people reach imagepp?"
        echo "  1) my domain with HTTPS (recommended, e.g. img.example.com)"
        echo "  2) the server's IP address, plain HTTP (testing only)"
        echo "  3) only this computer / home network (local PC, Raspberry Pi)"
        ask CHOICE "choose 1, 2 or 3" 1
        case "$CHOICE" in 1) MODE=domain ;; 2) MODE=ip ;; 3) MODE=local ;; *) die "please choose 1, 2 or 3" ;; esac
    fi
    if [[ "$MODE" == domain ]]; then
        [[ -n "$DOMAIN" ]] || ask DOMAIN "domain name (its DNS A record must point to this server)"
        [[ -n "$EMAIL" ]] || ask EMAIL "email for Let's Encrypt (optional)"
        DOMAIN=${DOMAIN#http://}; DOMAIN=${DOMAIN#https://}; DOMAIN=${DOMAIN%%/*}
        [[ "$DOMAIN" =~ ^[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)+$ ]] \
            || die "'$DOMAIN' is not a domain name"
        [[ -z "$EMAIL" || "$EMAIL" =~ ^[^@[:space:]]+@[^@[:space:]]+\.[^@[:space:]]+$ ]] || die "'$EMAIL' is not an email address"
    fi
fi

# ---------------------------------------------------------------- Docker
install_docker() {
    if command -v docker >/dev/null && docker compose version >/dev/null 2>&1; then
        say "Docker is already installed ($(docker --version | cut -d, -f1))"
        return
    fi
    $INSTALL_DOCKER || die "Docker with the compose plugin is missing (you passed --no-docker)"
    say "installing Docker from download.docker.com"
    # shellcheck disable=SC1091
    . /etc/os-release
    local distro=${ID:-ubuntu}
    [[ "$distro" == ubuntu || "$distro" == debian || "$distro" == raspbian ]] || distro=ubuntu
    [[ "$distro" == raspbian ]] && distro=debian
    local codename=${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}
    [[ -n "$codename" ]] || die "cannot tell the release codename from /etc/os-release"
    run apt-get update -qq
    run env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq ca-certificates curl gnupg >/dev/null
    run install -m 0755 -d /etc/apt/keyrings
    run curl -fsSL "https://download.docker.com/linux/$distro/gpg" -o /etc/apt/keyrings/docker.asc
    run chmod a+r /etc/apt/keyrings/docker.asc
    local line
    line="deb [arch=$(dpkg --print-architecture) signed-by=/etc/apt/keyrings/docker.asc] https://download.docker.com/linux/$distro $codename stable"
    if $DRY; then echo "[dry-run] write /etc/apt/sources.list.d/docker.list: $line"; else echo "$line" > /etc/apt/sources.list.d/docker.list; fi
    run apt-get update -qq
    run env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq docker-ce docker-ce-cli containerd.io \
        docker-buildx-plugin docker-compose-plugin >/dev/null
    run systemctl enable --now docker
}

# ---------------------------------------------------------------- firewall (80/443)
open_ports() {
    say "opening ports 80 and 443 (TCP, and 443/UDP for HTTP/3)"
    if command -v ufw >/dev/null && ufw status 2>/dev/null | grep -q '^Status: active'; then
        run ufw allow 80/tcp; run ufw allow 443/tcp; run ufw allow 443/udp
    fi
    command -v iptables >/dev/null || { say "no iptables here, nothing more to open"; return; }
    local changed=false spec
    for spec in "tcp 80" "tcp 443" "udp 443"; do
        # shellcheck disable=SC2086
        set -- $spec
        if iptables -C INPUT -p "$1" -m state --state NEW --dport "$2" -j ACCEPT 2>/dev/null; then continue; fi
        # insert before Oracle's final "REJECT --reject-with icmp-host-prohibited" (else rules after it never match)
        local pos
        pos=$(iptables -L INPUT --line-numbers -n 2>/dev/null | awk '$2=="REJECT"{print $1; exit}')
        if [[ -n "$pos" ]]; then
            run iptables -I INPUT "$pos" -p "$1" -m state --state NEW --dport "$2" -j ACCEPT
        elif [[ "$(iptables -S INPUT 2>/dev/null | head -1)" == "-P INPUT DROP" ]]; then
            run iptables -A INPUT -p "$1" -m state --state NEW --dport "$2" -j ACCEPT
        else
            continue   # INPUT accepts everything already
        fi
        changed=true
    done
    if $changed; then
        if ! command -v netfilter-persistent >/dev/null; then
            run sh -c 'echo "iptables-persistent iptables-persistent/autosave_v4 boolean true" | debconf-set-selections'
            run sh -c 'echo "iptables-persistent iptables-persistent/autosave_v6 boolean true" | debconf-set-selections'
            run env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq iptables-persistent >/dev/null
        fi
        run netfilter-persistent save
        say "firewall rules saved (they survive reboots)"
    else
        say "firewall already lets 80/443 in"
    fi
}

# ---------------------------------------------------------------- files
fetch_files() {
    run install -d -m 0755 "$DIR"
    local f
    for f in docker-compose.yml Caddyfile .env.example install.sh update.sh restore.sh; do
        if [[ -n "$HERE" ]]; then
            run install -m 0644 "$HERE/$f" "$DIR/$f.new"        # from a git checkout of the repo
        else
            run curl -fsSL "$REPO_RAW/$REF/deploy/$f" -o "$DIR/$f.new"
        fi
        run mv -f "$DIR/$f.new" "$DIR/$f"                       # new file, so a running copy is not disturbed
    done
    run chmod 0755 "$DIR/install.sh" "$DIR/update.sh" "$DIR/restore.sh"
}

public_ip() {
    curl -fsS -4 --max-time 5 https://api.ipify.org 2>/dev/null \
        || curl -fsS -4 --max-time 5 https://ifconfig.me 2>/dev/null \
        || hostname -I 2>/dev/null | awk '{print $1}'
}

write_env() {
    local key secret site profiles public proxy bind
    key=$(openssl rand -hex 32)
    secret=$(openssl rand -hex 32)
    case "$MODE" in
        domain) site=$DOMAIN; profiles=server; public="https://$DOMAIN"; proxy=true; bind=127.0.0.1 ;;
        ip)     site=":80"; profiles=server; public="http://$(public_ip)"; proxy=true; bind=127.0.0.1 ;;
        local)  site=":80"; profiles=""; public=""; proxy=false; bind=127.0.0.1; $LAN && bind=0.0.0.0 ;;
    esac
    local body template="$DIR/.env.example"
    [[ -f "$template" ]] || template="$HERE/.env.example"   # dry-run: nothing downloaded yet
    [[ -f "$template" ]] || { $DRY && { echo "[dry-run] write $ENV_FILE from .env.example with new keys"; NEW_KEY=x; return; }; die "missing $template"; }
    body=$(sed -e "s|^COMPOSE_PROFILES=.*|COMPOSE_PROFILES=$profiles|" \
               -e "s|^SITE_ADDRESS=.*|SITE_ADDRESS=$site|" \
               -e "s|^ACME_EMAIL=.*|ACME_EMAIL=$EMAIL|" \
               -e "s|^LOCAL_BIND=.*|LOCAL_BIND=$bind|" \
               -e "s|^IMAGEPP_IMAGE=.*|IMAGEPP_IMAGE=$IMAGE|" \
               -e "s|^API_KEY=.*|API_KEY=$key|" \
               -e "s|^MASTER_SECRET=.*|MASTER_SECRET=$secret|" \
               -e "s|^PUBLIC_URL=.*|PUBLIC_URL=$public|" \
               -e "s|^BEHIND_PROXY=.*|BEHIND_PROXY=$proxy|" "$template")
    if $DRY; then
        echo "[dry-run] write $ENV_FILE (mode 600):"
        echo "$body" | grep -v '^#' | grep -v '^$' | sed -e 's/^\(API_KEY\|MASTER_SECRET\)=.*/\1=<random 64 hex>/' -e 's/^/    /'
    else
        (umask 077; echo "$body" > "$ENV_FILE")
    fi
    NEW_KEY=$key
}

envget() { sed -n "s/^$1=//p" "$ENV_FILE" | tail -1; }

compose() { run docker compose --project-directory "$DIR" -f "$DIR/docker-compose.yml" "$@"; }

wait_healthy() {
    $DRY && { echo "[dry-run] wait for http://127.0.0.1:${LOCAL_PORT}/health"; return; }
    local _
    for _ in $(seq 1 60); do
        if curl -fsS "http://127.0.0.1:${LOCAL_PORT}/health" >/dev/null 2>&1; then return 0; fi
        sleep 2
    done
    compose logs --tail 50 imagepp || true
    die "imagepp did not answer /health within 2 minutes (log above)"
}

# ---------------------------------------------------------------- go
if $EXISTING; then
    say "existing install in $DIR: upgrading (keys, settings and data stay)"
    MODE=$( [[ -n "$(envget COMPOSE_PROFILES)" ]] && echo server || echo local )
else
    say "installing imagepp into $DIR ($MODE mode)"
fi
# firewall first: the saved rules then hold only ours, Docker adds its own at every start
[[ "$MODE" != local ]] && open_ports
install_docker
fetch_files
NEW_KEY=""
if ! $EXISTING; then
    write_env
elif [[ -n "$IMAGE" && "$IMAGE" != "ghcr.io/araham7/imagepp:latest" ]]; then
    run sed -i "s|^IMAGEPP_IMAGE=.*|IMAGEPP_IMAGE=$IMAGE|" "$ENV_FILE"
fi
if $DRY && ! $EXISTING; then LOCAL_PORT=4000; else LOCAL_PORT=$(envget LOCAL_PORT); LOCAL_PORT=${LOCAL_PORT:-4000}; fi

say "downloading the image (first time: a few minutes)"
if ! compose pull --quiet; then
    warn "could not download $(envget IMAGEPP_IMAGE 2>/dev/null || echo the image); starting the copy already on this machine"
    warn "a new install needs the image public on ghcr.io (docs/deploy/oracle.md, troubleshooting)"
fi
compose up -d --remove-orphans
wait_healthy
run docker image prune -f >/dev/null 2>&1 || true

URL=""
if ! $DRY || $EXISTING; then URL=$(envget PUBLIC_URL); fi
[[ -n "$URL" ]] || URL="http://localhost:$LOCAL_PORT"
$DRY && ! $EXISTING && case "$MODE" in domain) URL="https://$DOMAIN" ;; ip) URL="http://<server-ip>" ;; esac

echo
say "imagepp is running: $URL   (health: $URL/health)"
if [[ -n "$NEW_KEY" ]]; then
    echo
    echo "  Your API key (shown only now; it is also in $ENV_FILE):"
    echo
    if $DRY; then echo "      <random 64 hex characters>"; else echo "      $NEW_KEY"; fi
    echo
    echo "  Try it:  curl -H \"Authorization: Bearer <API key>\" -F file=@photo.jpg $URL/api/v1/upload"
fi
if [[ "$MODE" == ip ]] || [[ "$URL" == http://* && "$MODE" != local ]]; then
    warn "plain HTTP: the API key travels unencrypted. Add a domain later: docs/deploy/oracle.md (step 7)."
fi
[[ "$MODE" == server || "$MODE" == domain || "$MODE" == ip ]] && \
    echo "  Oracle Cloud: also open 80/443 in the VCN Security List (docs/deploy/oracle.md, step 3)."
echo "  Update later:   sudo $DIR/update.sh"
echo "  Backups to R2:  fill the R2_* lines in $ENV_FILE, then sudo $DIR/update.sh (docs/deploy/backup.md)"
