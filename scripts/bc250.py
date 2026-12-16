"""Acceso a la AMD BC-250 de pruebas por SSH (paramiko en tools/pylibs, sin instalar nada).

Credenciales en tools/bc250.secret (ignorado por git):
    host=192.168.1.150
    user=...
    password=...

Todo lo que se hace en la BC-250 vive en ~/gta-spatial-wm-dev (REMOTE_ROOT): borrar esa
carpeta deja la máquina como estaba.

Uso:
    python scripts/bc250.py run "<comando>" [--timeout S]   ejecuta en REMOTE_ROOT
    python scripts/bc250.py sync                            sube source/ y scripts/ (tar)
    python scripts/bc250.py get <remoto> <local>            descarga un archivo
    python scripts/bc250.py put <local> <remoto>            sube un archivo
"""
import io
import os
import sys
import tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools", "pylibs"))
import paramiko  # noqa: E402

REMOTE_ROOT = "gta-spatial-wm-dev"

# La consola de Windows usa cp1252: sin esto, un carácter Unicode en la salida remota aborta el script.
sys.stdout.reconfigure(encoding="utf-8", errors="replace")


def load_secret():
    cfg = {}
    with open(os.path.join(ROOT, "tools", "bc250.secret"), encoding="utf-8") as f:
        for line in f:
            if "=" in line:
                k, v = line.strip().split("=", 1)
                cfg[k] = v
    return cfg


def connect():
    cfg = load_secret()
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(cfg["host"], username=cfg["user"], password=cfg["password"], timeout=10,
                   look_for_keys=False, allow_agent=False)
    return client


def run(client, command, timeout=120):
    full = f"mkdir -p ~/{REMOTE_ROOT} && cd ~/{REMOTE_ROOT} && {command}"
    _, stdout, stderr = client.exec_command(full, timeout=timeout, get_pty=False)
    out = stdout.read().decode("utf-8", "replace")
    err = stderr.read().decode("utf-8", "replace")
    code = stdout.channel.recv_exit_status()
    sys.stdout.write(out)
    if err:
        sys.stdout.write(err)
    return code


def sync(client):
    buf = io.BytesIO()
    excluded = {"target", "build", ".git"}

    def keep(info):
        parts = info.name.replace("\\", "/").split("/")
        return None if any(p in excluded for p in parts) else info

    with tarfile.open(fileobj=buf, mode="w:gz") as tar:
        for top in ("source", "scripts"):
            tar.add(os.path.join(ROOT, top), arcname=top, filter=keep)
    buf.seek(0)
    sftp = client.open_sftp()
    run(client, "true")
    remote_tar = f"{REMOTE_ROOT}/upload.tar.gz"
    sftp.putfo(buf, remote_tar)
    sftp.close()
    return run(client, "rm -rf source scripts && tar xzf upload.tar.gz && rm upload.tar.gz && "
                       "chmod +x scripts/*.sh scripts/*.py source/session/*.sh && mkdir -p tools target debug frames && echo sync-ok")


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    client = connect()
    try:
        cmd = sys.argv[1]
        if cmd == "run":
            timeout = 120
            args = sys.argv[2:]
            if "--timeout" in args:
                i = args.index("--timeout")
                timeout = int(args[i + 1])
                del args[i:i + 2]
            return run(client, " ".join(args), timeout)
        if cmd == "sync":
            return sync(client)
        if cmd == "get":
            sftp = client.open_sftp()
            remote = sys.argv[2] if sys.argv[2].startswith("/") else f"{REMOTE_ROOT}/{sys.argv[2]}"
            sftp.get(remote, sys.argv[3])
            sftp.close()
            return 0
        if cmd == "put":
            sftp = client.open_sftp()
            remote = sys.argv[3] if sys.argv[3].startswith("/") else f"{REMOTE_ROOT}/{sys.argv[3]}"
            sftp.put(sys.argv[2], remote)
            sftp.close()
            return 0
        print(__doc__)
        return 2
    finally:
        client.close()


if __name__ == "__main__":
    sys.exit(main())
