# Run imagepp for free on Oracle Cloud (from your phone)

You get a small Linux server for free, put imagepp on it with one command and reach it at
`https://your-domain` (or the server's IP). Everything below works in a phone browser; no PC needed.

> **What is free (December 2026).** Oracle's *Always Free* Ampere A1 allowance is now **2 OCPU and
> 12 GB RAM** (it was 4 OCPU / 24 GB until June 15, 2026), plus 200 GB of disk in total and 10 TB of
> outbound traffic a month. That is plenty for imagepp. Check the current numbers on
> [Oracle's Always Free page](https://docs.oracle.com/en-us/iaas/Content/FreeTier/resourceref.htm);
> if they change again, use whatever "Always Free-eligible" shows.

## 1. Create the account

1. Open **https://signup.cloud.oracle.com** and sign up.
2. **Home region**: choose it carefully, it cannot be changed later and free servers only run there.
   Pick one near your users; big regions (e.g. India West (Mumbai), Singapore, Frankfurt, Ashburn)
   sometimes have no free capacity; smaller ones (Hyderabad, Marseille, Zurich…) often do.
3. A card is needed for identity verification. Always Free resources cost nothing; you are not
   charged unless you upgrade *and* create paid resources.

## 2. Create the server (VM)

1. Menu ☰ → **Compute** → **Instances** → **Create instance**.
2. **Name**: `imagepp`.
3. **Image and shape** → *Edit*:
   - **Change image** → **Canonical Ubuntu** → **24.04** (22.04 also works) → *Select*.
   - **Change shape** → **Ampere** → **VM.Standard.A1.Flex** → **2 OCPU, 12 GB memory**
     (the "Always Free-eligible" label must show) → *Select shape*.
4. **Networking**: *Create new virtual cloud network* and *Create new public subnet* (defaults are
   fine); **Assign a public IPv4 address: Yes**.
5. **Add SSH keys**: *Generate a key pair for me* → **Save private key** (a file like
   `ssh-key-2026-12-20.key` lands in your phone's Downloads). Keep it safe: it is the only way in.
6. **Boot volume**: default (about 47 GB) is fine; you can go up to 200 GB for free.
7. **Create**. After a minute the state is **Running**; copy the **Public IP address**.

## 3. Open ports 80 and 443 in Oracle's firewall

Oracle blocks web traffic twice: in the cloud network (here) and inside Ubuntu (the installer
fixes that one).

1. On the instance page click the **subnet** link → **Security Lists** → **Default Security List…**
2. **Add Ingress Rules**:
   - Source CIDR `0.0.0.0/0`, IP protocol **TCP**, Destination port range **80** → *Add*.
   - Again with **443**.
   - Optional (HTTP/3): Source `0.0.0.0/0`, **UDP**, port **443**.

## 4. Open a terminal on the server

Either way works on a phone:

- **Oracle Cloud Shell** (in the browser): the `>_` icon at the top of the Oracle console opens a
  terminal. Its menu ⚙ → **Upload** → choose your `.key` file. Then:

  ```bash
  chmod 600 ~/ssh-key-*.key
  ssh -i ~/ssh-key-*.key ubuntu@YOUR_PUBLIC_IP
  ```

  Answer `yes` to the fingerprint question.
- **Termius** (free app for Android / iPhone): *Keychain* → *+* → *Import key* (your `.key` file);
  *Hosts* → *+* → address = public IP, username `ubuntu`, key = the imported one → connect.

You are in when the prompt shows `ubuntu@imagepp:~$`.

## 5. (Recommended) a domain name

HTTPS needs a domain. Options:

- **A domain you own** (any registrar, or Cloudflare): add a DNS record **A** · name `img` (or `@`) ·
  value = the public IP. In Cloudflare set **Proxy status: DNS only** (grey cloud) at least for the
  first start, so the certificate can be issued.
- **Free**: [DuckDNS](https://www.duckdns.org) gives `yourname.duckdns.org`; type the public IP as
  its "current ip".

Check from the phone browser: `https://dnschecker.org` → your name → it should show the IP.

No domain yet? Use `--ip-only` below to try it out over plain HTTP, and add the domain later (step 7).

## 6. Install (one line)

With a domain:

```bash
curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --domain img.example.com --email you@example.com
```

Without a domain (plain HTTP, testing only):

```bash
curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --ip-only
```

It takes 2–5 minutes: Docker is installed, ports 80/443 opened, keys generated, the image
`ghcr.io/araham7/imagepp` downloaded and started. At the end it prints:

```
==> imagepp is running: https://img.example.com
  Your API key (shown only now; it is also in /opt/imagepp/.env):
      3f9c…64 characters…
```

**Copy the API key now** (a password manager or notes app). Test from the phone browser:
`https://img.example.com/health` shows `{"status":"ok",…}`.

Upload a test image from the server terminal:

```bash
curl -o test.jpg https://raw.githubusercontent.com/Araham7/imagepp/main/tests/fixtures/scene.jpg
curl -H "Authorization: Bearer YOUR_API_KEY" -F file=@test.jpg https://img.example.com/api/v1/upload
```

Open the `url` from the answer; put `w_300,h_300,c_fill/` before the id for a square thumbnail.

## 7. Everyday commands

| What | Command |
|------|---------|
| update to the newest version (keys + data stay) | `sudo /opt/imagepp/update.sh` |
| change settings | `sudo nano /opt/imagepp/.env`, then `sudo /opt/imagepp/update.sh` |
| server log | `cd /opt/imagepp && sudo docker compose logs -f imagepp` |
| restart | `cd /opt/imagepp && sudo docker compose restart` |
| see the API key again | `sudo grep API_KEY /opt/imagepp/.env` |
| backups to Cloudflare R2 | [backup.md](backup.md) |

**Add a domain later** (after `--ip-only`): point the DNS record at the IP (step 5), then in
`/opt/imagepp/.env` set `SITE_ADDRESS=img.example.com`, `PUBLIC_URL=https://img.example.com`,
`ACME_EMAIL=you@example.com` and run `sudo /opt/imagepp/update.sh`.

**Settings worth knowing** (in `.env`, details in the README's Configuration table):
`CLIENT_URL` (your website, for CORS), `MAX_UPLOAD_SIZE` (+ `PROXY_MAX_BODY` a bit above it),
`ALLOW_PDF=true`, `CACHE_MAX_SIZE`.

## Troubleshooting

- **"Out of capacity for shape VM.Standard.A1.Flex"** when creating the VM: free Ampere servers
  are popular.
  - Try another **Availability domain** (AD-1 / AD-2 / AD-3) in the same create form.
  - Start smaller (1 OCPU, 6 GB) and grow later: instance → *Edit* → shape.
  - Try again at other times of day; capacity is freed all the time.
  - Upgrading the account to *Pay As You Go* usually removes the capacity problem and stops idle
    reclaiming; the Always Free allowance still applies, but anything beyond it is billed, so set a
    **budget alert** (Billing → Budgets) if you do.
- **Idle servers can be reclaimed** on free accounts: Oracle may stop an Always Free instance whose
  CPU, network *and* memory use all stayed under 20 % for 7 days. A busy imagepp is fine; a test
  server nobody uses may be stopped. You can start it again from the console; keep backups on
  ([backup.md](backup.md)).
- **The browser cannot reach the server**: check the Security List rules (step 3); then
  `curl -I http://localhost:4000/health` on the server; then `sudo docker compose -f /opt/imagepp/docker-compose.yml ps`.
- **No HTTPS certificate**: the DNS record must point at this IP *before* the first start, and
  Cloudflare must be *DNS only*. See `sudo docker compose -f /opt/imagepp/docker-compose.yml logs caddy`;
  after fixing DNS run `sudo /opt/imagepp/update.sh`.
- **`denied` / `unauthorized` while downloading the image**: the image on ghcr.io must be public
  (the repo owner makes it public once in GitHub → Packages → imagepp → Package settings → Change
  visibility → Public).
- **Lost the SSH key**: instance page → *Console connection* (Cloud Shell) still lets you in, or
  create a new VM and restore from your backup.
