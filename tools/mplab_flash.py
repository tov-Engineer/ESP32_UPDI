#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""MPLAB Flash — прошивка tinyAVR через ESP32 UPDI Programmer.

Берёт Intel HEX (выход сборки MPLAB X), отправляет двоичный образ на ESP32
по HTTP (/flash) и печатает результат. Внешние модули не нужны.

Примеры:
  python mplab_flash.py --ip 192.168.1.50 --hex fw.hex
  python mplab_flash.py --ip 192.168.1.50 --hex fw.hex --erase --hv
  python mplab_flash.py --project "D:\\proj\\Blink.X" --is-debug "${IsDebug}"

Шаг после сборки в MPLAB X (Project Properties -> Building):
  python "<путь>\\tools\\mplab_flash.py" --ip 192.168.1.50 ^
      --hex "${DISTDIR}/${PROJECTNAME}.${IMAGE_TYPE}.hex" --is-debug "${IsDebug}"
"""
from __future__ import annotations

import argparse
import json
import os
import secrets
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

MAX_FLASH = 32768
REGIONS = {
    0x810000: ("eeprom", "EEPROM"),
    0x820000: ("fuses", "фьюзы"),
    0x830000: ("lock", "LOCKBIT"),
    0x840000: ("sig", "сигнатура"),
    0x850000: ("user", "USERROW"),
}
FUSE_NAMES = {
    0: "WDTCFG", 1: "BODCFG", 2: "OSCCFG", 4: "TCD0CFG",
    5: "SYSCFG0", 6: "SYSCFG1", 7: "APPEND", 8: "BOOTEND", 10: "LOCKBIT",
}


class FlashError(Exception):
    """Ошибка, при которой прошивать нечего или нечем."""


def say(text: str) -> None:
    print(f"[UPDI] {text}", flush=True)


def parse_hex(text: str):
    """Intel HEX -> (образ Flash с адреса 0, остальные области)."""
    flash = bytearray(b"\xff" * MAX_FLASH)
    top = 0
    base = 0
    extras = {key: {} for key, _title in REGIONS.values()}

    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise FlashError(f"строка {lineno}: нет «:»")
        try:
            data = bytes.fromhex(line[1:])
        except ValueError as exc:
            raise FlashError(f"строка {lineno}: неверный hex ({exc})") from None
        if len(data) < 5:
            raise FlashError(f"строка {lineno}: слишком короткая запись")
        count = data[0]
        if len(data) != count + 5:
            raise FlashError(f"строка {lineno}: неверная длина записи")
        if sum(data) & 0xFF:
            raise FlashError(f"строка {lineno}: ошибка контрольной суммы")
        addr = (data[1] << 8) | data[2]
        rtype = data[3]
        payload = data[4:4 + count]

        if rtype == 0:
            for i, value in enumerate(payload):
                a = base + addr + i
                if a < 0x800000:
                    if a >= MAX_FLASH:
                        raise FlashError(
                            f"строка {lineno}: адрес Flash 0x{a:x} больше 32 КБ")
                    flash[a] = value
                    if a + 1 > top:
                        top = a + 1
                    continue
                for start, (key, _title) in REGIONS.items():
                    if start <= a < start + 0x10000:
                        extras[key][a - start] = value
                        break
                else:
                    raise FlashError(
                        f"строка {lineno}: неизвестная область памяти 0x{a:x}")
        elif rtype == 1:
            break
        elif rtype == 2:
            if count < 2:
                raise FlashError(f"строка {lineno}: короткая запись типа 2")
            base = ((payload[0] << 8) | payload[1]) << 4
        elif rtype == 4:
            if count < 2:
                raise FlashError(f"строка {lineno}: короткая запись типа 4")
            base = ((payload[0] << 8) | payload[1]) << 16

    if top == 0:
        raise FlashError("в HEX нет данных для Flash")
    return bytes(flash[:top]), extras


def describe_extras(extras) -> None:
    fuses = extras.get("fuses") or {}
    if fuses:
        parts = [f"{FUSE_NAMES.get(off, '+' + str(off))}=0x{fuses[off]:02X}"
                 for off in sorted(fuses)]
        say("В HEX есть фьюзы: " + ", ".join(parts))
        say("они НЕ записываются при прошивке Flash — только через раздел «Фьюзы»")
    if extras.get("lock"):
        say("В HEX есть LOCKBIT — пропущен")
    if extras.get("eeprom"):
        say(f"В HEX есть EEPROM ({len(extras['eeprom'])} Б) — пропущена")
    for key, title in (("sig", "сигнатура"), ("user", "USERROW")):
        if extras.get(key):
            say(f"В HEX есть {title} ({len(extras[key])} Б) — пропущено")


def find_hex(project: Path) -> Path:
    dist = project / "dist"
    if not dist.is_dir():
        raise FlashError(f"не найдена папка dist в {project}")
    files = sorted(dist.rglob("*.hex"),
                   key=lambda p: p.stat().st_mtime, reverse=True)
    if not files:
        raise FlashError(f"в {dist} нет .hex — проект ещё не собран?")
    return files[0]


def multipart_body(field: str, filename: str, content: bytes):
    boundary = "----ESP32UPDI" + secrets.token_hex(8)
    head = (
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="{field}"; '
        f'filename="{filename}"\r\n'
        "Content-Type: application/octet-stream\r\n\r\n"
    ).encode("ascii")
    tail = f"\r\n--{boundary}--\r\n".encode("ascii")
    return head + content + tail, boundary


def request_json(opener, url: str, data=None, headers=None,
                 timeout: float = 10.0, method=None):
    req = urllib.request.Request(url, data=data, headers=headers or {},
                                 method=method)
    try:
        with opener.open(req, timeout=timeout) as resp:
            body = resp.read()
    except urllib.error.HTTPError as exc:
        text = exc.read().decode("utf-8", "replace")[:300]
        raise FlashError(f"HTTP {exc.code} от ESP32: {text}") from None
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        reason = getattr(exc, "reason", exc)
        raise FlashError(
            f"нет связи с ESP32 по {url}: {reason}. "
            "Проверьте адрес; если это имя .local — mDNS есть не во всех ОС и сетях, "
            "попробуйте IP из монитора порта") from None
    try:
        return json.loads(body.decode("utf-8"))
    except Exception:
        raise FlashError(f"неожиданный ответ ESP32: {body[:200]!r}") from None


def ensure_power(opener, base: str, auto_on: bool) -> None:
    power = request_json(opener, base + "/power", timeout=5.0)
    if power.get("on"):
        return
    if not auto_on:
        raise FlashError(
            "питание ATtiny выключено — включите на странице или уберите --no-power-on")
    say("питание ATtiny выключено — включаю")
    body = urllib.parse.urlencode({"on": "1"}).encode("ascii")
    power = request_json(
        opener, base + "/power", data=body, method="POST",
        headers={"Content-Type": "application/x-www-form-urlencoded"}, timeout=5.0)
    if not power.get("on"):
        raise FlashError("не удалось включить питание ATtiny")


def _mdns_encode_name(name: str) -> bytes:
    out = bytearray()
    for label in name.rstrip(".").split("."):
        data = label.encode("ascii")
        if not 0 < len(data) < 64:
            raise ValueError("неверная метка имени")
        out.append(len(data))
        out += data
    out.append(0)
    return bytes(out)


def _mdns_read_name(data: bytes, off: int):
    labels = []
    while True:
        if off >= len(data):
            raise ValueError("обрезанное имя")
        length = data[off]
        if length == 0:
            return ".".join(labels), off + 1
        if length & 0xC0 == 0xC0:
            if off + 1 >= len(data):
                raise ValueError("обрезанный указатель")
            ptr = struct.unpack_from(">H", data, off)[0] & 0x3FFF
            sub, _ = _mdns_read_name(data, ptr)
            labels.append(sub)
            return ".".join(labels), off + 2
        off += 1
        labels.append(data[off:off + length].decode("ascii", "replace"))
        off += length


def mdns_lookup(name: str, timeout: float = 2.0):
    """Спросить A-запись имени .local прямо по mDNS, минуя системный резолвер.

    На некоторых ПК системный резолвер подмешивает в ответ чужие mDNS-записи
    (например, адрес самого компьютера), и соединение зависает до таймаута.
    Прямой запрос выбирает запись, у которой владелец совпадает с именем.
    """
    try:
        qname = _mdns_encode_name(name)
    except Exception:
        return None
    packet = struct.pack(">HHHHHH", 0, 0, 1, 0, 0, 0) + qname + struct.pack(">HH", 1, 1)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    try:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.settimeout(0.25)
        sock.sendto(packet, ("224.0.0.251", 5353))
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                data, _addr = sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                if len(data) < 12:
                    continue
                _id, flags, qd, an, ns, ar = struct.unpack_from(">HHHHHH", data, 0)
                if not flags & 0x8000:
                    continue
                off = 12
                for _ in range(qd):
                    _, off = _mdns_read_name(data, off)
                    off += 4
                for _ in range(an + ns + ar):
                    owner, off = _mdns_read_name(data, off)
                    rtype, rclass, _ttl, rdlen = struct.unpack_from(">HHIH", data, off)
                    off += 10
                    rdata = data[off:off + rdlen]
                    off += rdlen
                    if (rtype == 1 and (rclass & 0x7FFF) == 1 and rdlen == 4
                            and owner.lower() == name.lower()):
                        return ".".join(str(b) for b in rdata)
            except Exception:
                continue
    finally:
        sock.close()
    return None


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="Прошивка tinyAVR через ESP32 UPDI Programmer (MPLAB X post-build)")
    p.add_argument("--ip",
                   help="адрес или имя ESP32: 192.168.1.50 или esp32-updi.local "
                        "(по умолчанию esp32-updi.local; можно задать переменной UPDI_IP)")
    p.add_argument("--hex", help="файл Intel HEX")
    p.add_argument("--project", default=".",
                   help="папка проекта MPLAB X: ищется самый свежий dist/**/*.hex")
    p.add_argument("--is-debug", default="",
                   help="значение ${IsDebug} из MPLAB X; при true прошивка пропускается")
    p.add_argument("--erase", action="store_true", help="Chip Erase перед записью")
    p.add_argument("--no-verify", action="store_true", help="не проверять записанное")
    p.add_argument("--hv", action="store_true",
                   help="высоковольтный вход (PA0 переведён в GPIO/RESET)")
    p.add_argument("--no-power-on", action="store_true",
                   help="не включать питание цели автоматически")
    p.add_argument("--timeout", type=float, default=180.0,
                   help="таймаут HTTP, секунд (по умолчанию 180)")
    p.add_argument("--dry-run", action="store_true",
                   help="только разобрать HEX, на ESP32 ничего не отправлять")
    return p


def setup_stdio() -> None:
    """MPLAB X читает вывод post-build как UTF-8, а Python в pipe пишет в кодировке
    системы (cp1251) — поэтому переводим stdout и stderr в UTF-8 явно."""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


def main(argv=None) -> int:
    setup_stdio()
    args = build_parser().parse_args(argv)

    try:
        is_debug = args.is_debug.strip().lower()
        if is_debug in ("true", "1"):
            say("отладочная сборка — прошивка пропущена")
            return 0
        if is_debug not in ("", "false", "0"):
            raise FlashError(
                f"неожидаемое значение --is-debug: {args.is_debug!r} "
                "(вставьте макрос IsDebug кнопкой Insert Macro)")

        if args.hex:
            if "${" in args.hex:
                raise FlashError("в --hex остался нераскрытый макрос MPLAB X")
            hex_path = Path(args.hex)
            if not hex_path.is_file():
                raise FlashError(f"файл не найден: {hex_path}")
        else:
            hex_path = find_hex(Path(args.project))

        try:
            text = hex_path.read_text(encoding="utf-8")
        except UnicodeDecodeError:
            text = hex_path.read_text(encoding="latin-1")

        image, extras = parse_hex(text)
        say(f"HEX: {hex_path}")
        say(f"Flash: {len(image)} Б")
        describe_extras(extras)

        if args.dry_run:
            say("dry-run: на ESP32 ничего не отправлялось")
            return 0

        host = args.ip or os.environ.get("UPDI_IP") or "esp32-updi.local"
        base = (host if "://" in host else "http://" + host).rstrip("/")

        # .local резолвим сами: на Windows системный резолвер может вернуть
        # в ответ чужую mDNS-запись (адрес самого ПК), и соединение зависает
        # до таймаута, прежде чем попробуется правильный адрес.
        rest = base.split("://", 1)[1] if "://" in base else base
        name_port = rest.split("/", 1)[0]
        name, _sep, port = name_port.partition(":")
        if name.lower().endswith(".local"):
            started = time.time()
            ip = mdns_lookup(name)
            if ip:
                say(f"mDNS: {name} -> {ip} [{time.time() - started:.2f} с]")
                base = "http://" + ip + (":" + port if port else "")
            else:
                say(f"mDNS: {name} не ответил за {time.time() - started:.1f} с — "
                    "пробую системный резолвер")

        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        ensure_power(opener, base, not args.no_power_on)

        params = {
            "erase": "1" if args.erase else "0",
            "verify": "0" if args.no_verify else "1",
            "hv": "1" if args.hv else "0",
        }
        mode = "Chip Erase " + ("вкл" if args.erase else "выкл")
        mode += ", проверка " + ("выкл" if args.no_verify else "вкл")
        if args.hv:
            mode += ", HV"
        say("прошивка: " + mode)

        body, boundary = multipart_body("file", "fw.bin", image)
        url = base + "/flash?" + urllib.parse.urlencode(params)
        started = time.time()
        result = request_json(
            opener, url, data=body, method="POST",
            headers={"Content-Type": f"multipart/form-data; boundary={boundary}"},
            timeout=args.timeout)

        if result.get("ok"):
            msg = result.get("msg") or "готово"
            tries = result.get("tries")
            suffix = f" (попыток: {tries})" if tries and tries > 1 else ""
            say(f"OK: {msg}{suffix} [{time.time() - started:.1f} с]")
            return 0
        err = result.get("err") or "неизвестная ошибка"
        tries = result.get("tries")
        if tries and tries > 1:
            err += f" (попыток: {tries})"
        say("ОШИБКА: " + err)
        return 1
    except FlashError as exc:
        say("ОШИБКА: " + str(exc))
        return 1


if __name__ == "__main__":
    sys.exit(main())
