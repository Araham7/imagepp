# Run imagepp on your own computer or a Raspberry Pi

The same image `ghcr.io/araham7/imagepp` runs on 64-bit Intel/AMD PCs (Windows, macOS, Linux) and
on 64-bit ARM (Raspberry Pi 4/5, Apple Silicon Macs). imagepp is then at **http://localhost:4000**.

## Linux PC or Raspberry Pi (Ubuntu / Debian / Raspberry Pi OS 64-bit)

One line; it installs Docker if needed and does not touch the firewall:

```bash
curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --local
```

Add `--lan` to reach it from other devices at home (phone, laptop): `http://<pc-ip>:4000`
(`hostname -I` shows the IP). The API key is printed once and kept in `/opt/imagepp/.env`.

Raspberry Pi: use the **64-bit** OS (`uname -m` must say `aarch64`); 2 GB RAM or more is best.

Update later: `sudo /opt/imagepp/update.sh`.

## Windows or macOS (Docker Desktop)

1. Install **Docker Desktop** from https://www.docker.com/products/docker-desktop/ and start it.
2. Make a folder, e.g. `imagepp`, and download three files into it from
   https://github.com/Araham7/imagepp/tree/main/deploy: `docker-compose.yml`, `Caddyfile`,
   `.env.example`.
3. Rename `.env.example` to `.env` and edit it:
   - `COMPOSE_PROFILES=` (empty: no Caddy, local mode)
   - `BEHIND_PROXY=false`, `PUBLIC_URL=` (empty)
   - `API_KEY=` and `MASTER_SECRET=`: two **different** random strings of at least 32 characters
     (PowerShell 7: `[Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))`; macOS
     Terminal: `openssl rand -hex 32`)
   - `LOCAL_BIND=0.0.0.0` if other devices at home should reach it
4. In a terminal in that folder:

   ```bash
   docker compose up -d
   ```

5. Open http://localhost:4000/health. Upload:

   ```bash
   curl -H "Authorization: Bearer YOUR_API_KEY" -F file=@photo.jpg http://localhost:4000/api/v1/upload
   ```

Update: `docker compose pull` then `docker compose up -d`. Stop: `docker compose down` (data stays in
the `imagepp-data` volume; `down -v` deletes it).

## Plain `docker run` (no compose)

```bash
docker run -d --name imagepp -p 4000:4000 -v imagepp-data:/data \
  -e API_KEY=$(openssl rand -hex 32) -e MASTER_SECRET=$(openssl rand -hex 32) \
  ghcr.io/araham7/imagepp:latest
docker inspect -f '{{range .Config.Env}}{{println .}}{{end}}' imagepp | grep API_KEY   # your key
```

## Put a home server on the internet for free: Cloudflare Tunnel

No open ports, no public IP needed, HTTPS included. You need a domain on Cloudflare (free plan).

1. Cloudflare dashboard → **Zero Trust** → **Networks** → **Tunnels** → *Create a tunnel* →
   **Cloudflared** → name it `imagepp`.
2. It shows an install command with a token. Simplest with Docker (on the same machine):

   ```bash
   docker run -d --name cloudflared --restart unless-stopped --network imagepp_default \
     cloudflare/cloudflared:latest tunnel --no-autoupdate run --token YOUR_TUNNEL_TOKEN
   ```

3. **Public Hostname** → subdomain `img`, domain `example.com`, service **HTTP** ·
   `imagepp:4000` → *Save*.
4. In `.env` set `PUBLIC_URL=https://img.example.com` and `BEHIND_PROXY=true`, then
   `docker compose up -d` (or `sudo /opt/imagepp/update.sh`).

Raise Cloudflare's upload limit only if needed: the free plan accepts request bodies up to 100 MB.

## Good to know

- All data (originals, database, cache) is in the Docker volume `imagepp-data`. Back it up to
  Cloudflare R2 the same way as on a server: [backup.md](backup.md).
- The image runs as an unprivileged user (uid 10001) and checks itself every 30 s
  (`docker ps` shows `healthy`).
- Licenses of everything inside the image: `/usr/share/doc/imagepp/THIRD-PARTY-NOTICES.md`.
