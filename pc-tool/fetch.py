#!/usr/bin/env python3
"""photo-upload-server（M5Stack CoreS3 Lite）から請求書の写真を取り込む。

1時間ごとにタスクスケジューラ（Mac で試すなら cron など）から起動する想定。
端末がつながっていなければ、何もせずに終了する。

流れ: 端末を探す → PING → 相互認証（HELLO/AUTH）→ LIST → 1枚ずつ GET → CRC確認
      → 保存（HEICはJPEGに変換）→ 台帳に記録 → DEL
"""
from __future__ import annotations

import configparser
import hashlib
import hmac
import io
import json
import logging
import logging.handlers
import os
import secrets
import sys
import tempfile
import time
import zlib
from pathlib import Path

import serial
from serial.tools import list_ports

APP_ID = "photo-upload-server"
ESPRESSIF_VID = 0x303A
MIN_PASSPHRASE_LEN = 12
LOCK_STALE_SEC = 2 * 60 * 60

if getattr(sys, "frozen", False):  # PyInstallerでexe化したとき
    BASE_DIR = Path(sys.executable).resolve().parent
else:
    BASE_DIR = Path(__file__).resolve().parent

log = logging.getLogger(APP_ID)


class ProtocolError(Exception):
    """通信の失敗。つなぎ直せば回復する可能性がある。"""


class AuthError(Exception):
    """認証の失敗。つなぎ直しても回復しない（設定の見直しが必要）。"""


# ---------------------------------------------------------------- 端末との通信


class Device:
    def __init__(self, port: str):
        self.port = port
        self.ser = serial.Serial(port, 115200, timeout=5, write_timeout=5)
        time.sleep(0.3)
        self.ser.reset_input_buffer()

    def close(self) -> None:
        try:
            self.ser.close()
        except Exception:
            pass

    def _send(self, line: str) -> None:
        try:
            self.ser.write((line + "\n").encode("ascii"))
        except serial.SerialException as e:
            raise ProtocolError(f"送信に失敗しました: {e}") from e

    def _readline(self, timeout: float = 5.0) -> str:
        self.ser.timeout = timeout
        try:
            raw = self.ser.readline()
        except serial.SerialException as e:
            raise ProtocolError(f"受信に失敗しました: {e}") from e
        if not raw.endswith(b"\n"):
            raise ProtocolError("応答がタイムアウトしました")
        return raw.decode("ascii", errors="replace").strip()

    def _read_exact(self, n: int, timeout: float) -> bytes:
        deadline = time.monotonic() + timeout
        buf = bytearray()
        while len(buf) < n:
            remain = deadline - time.monotonic()
            if remain <= 0:
                raise ProtocolError(f"受信がタイムアウトしました（{len(buf)}/{n}バイト）")
            self.ser.timeout = min(remain, 1.0)
            try:
                buf += self.ser.read(min(65536, n - len(buf)))
            except serial.SerialException as e:
                raise ProtocolError(f"受信に失敗しました: {e}") from e
        return bytes(buf)

    def command(self, line: str, timeout: float = 5.0) -> str:
        self._send(line)
        return self._readline(timeout)

    def ping(self) -> bool:
        try:
            return self.command("PING", timeout=2).startswith(f"OK {APP_ID}/")
        except ProtocolError:
            return False

    def authenticate(self, passphrase: str) -> None:
        key = passphrase.encode("utf-8")
        nonce_p = secrets.token_hex(16)
        resp = self.command(f"HELLO {nonce_p}")
        parts = resp.split()
        if parts[:1] == ["ERR"]:
            raise AuthError(f"端末が認証を受け付けませんでした: {resp}")
        if len(parts) != 3 or parts[0] != "CHAL":
            raise ProtocolError(f"想定外の応答です: {resp}")
        nonce_m, proof_m = parts[1], parts[2]

        # 先に端末が正しいパスフレーズを知っているか確かめる（偽物の端末から取り込まない）
        expected = hmac.new(key, f"M5{nonce_p}{nonce_m}".encode(), hashlib.sha256).hexdigest()
        if not hmac.compare_digest(expected, proof_m):
            raise AuthError("端末の証明が一致しません（パスフレーズが違うか、別の端末です）")

        proof_p = hmac.new(key, f"PC{nonce_m}{nonce_p}".encode(), hashlib.sha256).hexdigest()
        resp = self.command(f"AUTH {proof_p}")
        if resp != "OK":
            raise AuthError(f"端末がこのPCを認証しませんでした: {resp}")

    def list(self) -> list[tuple[str, int]]:
        self._send("LIST")
        items: list[tuple[str, int]] = []
        while True:
            line = self._readline()
            if line == "END":
                return items
            if line.startswith("ERR"):
                raise ProtocolError(f"一覧の取得に失敗しました: {line}")
            name, size = line.rsplit(" ", 1)
            items.append((name, int(size)))

    def get(self, name: str) -> tuple[bytes, int]:
        # 端末は送る前にCRCを計算するので、応答まで少し時間がかかる
        resp = self.command(f"GET {name}", timeout=30)
        parts = resp.split()
        if parts[:1] == ["ERR"]:
            raise ProtocolError(f"{name} を取得できませんでした: {resp}")
        if len(parts) != 3 or parts[0] != "OK":
            raise ProtocolError(f"想定外の応答です: {resp}")
        size, crc = int(parts[1]), int(parts[2], 16)
        data = self._read_exact(size, timeout=10 + size / (1024 * 1024) * 10)
        if zlib.crc32(data) & 0xFFFFFFFF != crc:
            raise ProtocolError(f"{name}: CRCが一致しません")
        return data, crc

    def bye(self) -> None:
        """認証を切る。ポートを閉じただけでは端末側に認証が残るため、最後に必ず送る。"""
        try:
            self.command("BYE", timeout=2)
        except ProtocolError:
            pass  # 端末側も60秒で切れる

    def delete(self, name: str) -> None:
        resp = self.command(f"DEL {name}")
        if resp != "OK":
            raise ProtocolError(f"{name} を端末から削除できませんでした: {resp}")


def find_port(setting: str) -> str | None:
    if setting and setting.lower() != "auto":
        return setting
    for p in list_ports.comports():
        if p.vid != ESPRESSIF_VID:
            continue
        try:
            dev = Device(p.device)
        except serial.SerialException as e:
            log.warning("%s を開けません（他のソフトが使用中かもしれません）: %s", p.device, e)
            continue
        try:
            if dev.ping():
                return p.device
        finally:
            dev.close()
    return None


# ---------------------------------------------------------------- 保存


class Ledger:
    """取り込み済みの記録。DELの前に切れて同じ画像をもう一度取ったとき、二重に保存しないために使う。"""

    def __init__(self, path: Path):
        self.path = path
        self.seen: dict[str, int] = {}
        if path.exists():
            for line in path.read_text(encoding="utf-8").splitlines():
                try:
                    rec = json.loads(line)
                    self.seen[rec["name"]] = rec["crc"]
                except (ValueError, KeyError):
                    continue

    def has(self, name: str, crc: int) -> bool:
        return self.seen.get(name) == crc

    def add(self, name: str, crc: int, saved_as: str) -> None:
        rec = {"name": name, "crc": crc, "saved": saved_as, "at": time.strftime("%Y-%m-%dT%H:%M:%S")}
        with self.path.open("a", encoding="utf-8") as f:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
            f.flush()
            os.fsync(f.fileno())
        self.seen[name] = crc


def heic_to_jpeg(data: bytes) -> bytes | None:
    try:
        import pillow_heif
        from PIL import Image, ImageOps
    except ImportError:
        log.warning("pillow-heif が入っていないため、HEICのまま保存します")
        return None
    pillow_heif.register_heif_opener()
    img = ImageOps.exif_transpose(Image.open(io.BytesIO(data))).convert("RGB")
    out = io.BytesIO()
    img.save(out, "JPEG", quality=95)
    return out.getvalue()


def unique_path(dest: Path, stem: str, ext: str) -> Path:
    candidate = dest / f"{stem}{ext}"
    i = 1
    while candidate.exists():
        candidate = dest / f"{stem}_{i}{ext}"
        i += 1
    return candidate


def save_image(dest: Path, name: str, data: bytes) -> Path:
    stem, ext = os.path.splitext(name)
    if ext.lower() == ".heic":
        converted = heic_to_jpeg(data)
        if converted is not None:
            data, ext = converted, ".jpg"
    target = unique_path(dest, stem, ext)
    # 一時ファイルに書いてから名前を変える（途中で落ちても半端なファイルを残さない）
    fd, tmp = tempfile.mkstemp(dir=dest, prefix=".tmp-", suffix=ext)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, target)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise
    return target


# ---------------------------------------------------------------- 多重起動防止


class SingleInstance:
    def __init__(self) -> None:
        self.path = Path(tempfile.gettempdir()) / f"{APP_ID}.lock"
        self.fd: int | None = None

    def acquire(self) -> bool:
        for _ in range(2):
            try:
                self.fd = os.open(self.path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
                os.write(self.fd, str(os.getpid()).encode())
                return True
            except FileExistsError:
                try:
                    if time.time() - self.path.stat().st_mtime > LOCK_STALE_SEC:
                        self.path.unlink()  # 異常終了で残ったロック
                        continue
                except FileNotFoundError:
                    continue
                return False
        return False

    def release(self) -> None:
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None
            try:
                self.path.unlink()
            except FileNotFoundError:
                pass


# ---------------------------------------------------------------- 本体


def read_text_any(path: Path) -> str:
    """メモ帳などで保存された設定ファイルを読む。

    UTF-8（BOM付きも）を先に試し、読めなければ Shift-JIS（cp932）として読む。
    日本語のフォルダ名を書いた config.ini を、古いメモ帳が ANSI で保存した場合に備える。
    """
    raw = path.read_bytes()
    try:
        return raw.decode("utf-8-sig")
    except UnicodeDecodeError:
        return raw.decode("cp932")


def load_config() -> configparser.ConfigParser:
    cfg = configparser.ConfigParser()
    path = BASE_DIR / "config.ini"
    if not path.is_file():
        raise SystemExit(f"設定ファイルがありません: {path}（config.example.ini をコピーして作成してください）")
    try:
        cfg.read_string(read_text_any(path), source=str(path))
    except UnicodeDecodeError:
        raise SystemExit(f"設定ファイルの文字コードを読めません: {path}（UTF-8で保存し直してください）")
    return cfg


# 全角の「￥」や U+00A5 の「¥」はパスの区切りにならないので、バックスラッシュに直す
_YEN_TO_BACKSLASH = str.maketrans({"￥": "\\", "¥": "\\"})


def resolve_dir(value: str, default: str) -> Path:
    p = Path((value or default).strip().translate(_YEN_TO_BACKSLASH))
    if not p.is_absolute():
        p = BASE_DIR / p
    p.mkdir(parents=True, exist_ok=True)
    return p


LEDGER_NAME = "imported.jsonl"


def ledger_path(dest: Path, log_dir: Path) -> Path:
    """台帳はログと同じフォルダに置く（保存先はOCRツールが読むので、画像以外を置かない）。

    以前の版は保存先に .imported.jsonl を置いていた。新しい場所に台帳がなければ移す。
    """
    path = log_dir / LEDGER_NAME
    old = dest / ".imported.jsonl"
    if old.is_file() and not path.exists():
        try:
            old.replace(path)
            log.info("台帳を移しました: %s -> %s", old, path)
        except OSError as e:
            log.warning("台帳を移せませんでした（古い場所のまま読みます）: %s", e)
            return old
    return path


def setup_logging(log_dir: Path) -> None:
    log.setLevel(logging.INFO)
    fmt = logging.Formatter("%(asctime)s %(levelname)s %(message)s")
    fh = logging.handlers.RotatingFileHandler(
        log_dir / "fetch.log", maxBytes=1_000_000, backupCount=5, encoding="utf-8"
    )
    fh.setFormatter(fmt)
    log.addHandler(fh)
    if sys.stderr is not None:  # --noconsole のexeでは stderr が無い
        sh = logging.StreamHandler()
        sh.setFormatter(fmt)
        log.addHandler(sh)


def import_all(port: str, passphrase: str, dest: Path, ledger: Ledger) -> tuple[int, int]:
    imported = skipped = 0
    try:
        dev = Device(port)
    except serial.SerialException as e:  # OSErrorの仲間なので、保存エラーと区別しておく
        raise ProtocolError(f"{port} を開けません: {e}") from e
    try:
        if not dev.ping():
            raise ProtocolError("端末がPINGに応答しません")
        dev.authenticate(passphrase)
        for name, _size in dev.list():
            data, crc = dev.get(name)
            if ledger.has(name, crc):
                log.info("取り込み済みのため保存を省略: %s", name)
                skipped += 1
            else:
                saved = save_image(dest, name, data)  # 失敗したら例外で抜け、DELしない
                ledger.add(name, crc, saved.name)
                log.info("保存しました: %s -> %s", name, saved.name)
                imported += 1
            dev.delete(name)
    finally:
        dev.bye()
        dev.close()
    return imported, skipped


def main() -> int:
    cfg = load_config()
    dest = resolve_dir(cfg.get("paths", "dest", fallback=""), "inbox")
    log_dir = resolve_dir(cfg.get("paths", "log", fallback=""), "logs")
    setup_logging(log_dir)

    passphrase = cfg.get("device", "passphrase", fallback="")
    if len(passphrase) < MIN_PASSPHRASE_LEN:
        log.error("config.ini の passphrase が未設定か短すぎます（%d文字以上）", MIN_PASSPHRASE_LEN)
        return 1

    lock = SingleInstance()
    if not lock.acquire():
        log.info("前回の実行が続いているため終了します")
        return 0
    try:
        port = find_port(cfg.get("device", "port", fallback="auto"))
        if not port:
            log.info("端末が見つかりません（未接続）")
            return 0
        ledger = Ledger(ledger_path(dest, log_dir))
        for attempt in (1, 2):
            try:
                imported, skipped = import_all(port, passphrase, dest, ledger)
                log.info("完了: 保存 %d枚、重複のため省略 %d枚", imported, skipped)
                return 0
            except ProtocolError as e:
                log.warning("通信エラー（%d回目）: %s", attempt, e)
                time.sleep(2)
        log.error("通信エラーが続いたため中断しました。次回の実行で取り直します")
        return 2
    except AuthError as e:
        log.error("認証エラー: %s", e)
        return 1
    except OSError as e:
        log.error("保存に失敗しました（端末側の画像は残しています）: %s", e)
        return 2
    finally:
        lock.release()


if __name__ == "__main__":
    sys.exit(main())
