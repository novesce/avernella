#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks Avernella's video messages with LINE for Android's own media code.

    tests/line_client_check.py [--xapk LINE.xapk] [clip ...]

From the LINE XAPK (default: the newest LINE_*.xapk in the repository) it
decompiles the one dex file that holds LINE's E2EE media crypto with jadx,
finds the key derivation, the verifying decryption stream and the 128 KiB
chunk digester by what their code does, compiles them with javac and runs
tests/line_client/LineVideoCheck.java over what Avernella would upload for
each clip (build/test-media -p /media/export-video). With no clips it makes
test clips in several formats with FFmpeg. LINE's code is decompiled into
build/line-client only; nothing of it is kept in the repository.

Needs jadx, a JDK, FFmpeg and a built build/test-media. Exit status 0 when
LINE's code accepts every clip.
"""
import argparse
import functools
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

print = functools.partial(print, flush=True)  # noqa: A001
ROOT = Path(__file__).resolve().parent.parent
WORK = ROOT / "build" / "line-client"
CHUNK_MARKER = b"data size cannot be exceeded 128 KiB"

# Helpers the media classes of LINE 26.19 call: Kotlin's standard library,
# obfuscated. Each stub keeps that library's documented behaviour; the
# driver checks the results against independent code.
STUBS = {
    "mm8/p.java": """package mm8;
public final class p {
\t/* copyInto(src, dst, destOffset, start, end), Kotlin's argument order. */
\tpublic static void c(int dstAt, int start, int end, byte[] src, byte[] dst) {
\t\tSystem.arraycopy(src, start, dst, dstAt, end - start);
\t}
\t/* copyInto with defaults: mask bit 2 = start 0, bit 3 = end = size. */
\tpublic static void i(byte[] src, byte[] dst, int dstAt, int start, int end, int mask) {
\t\tif ((mask & 4) != 0) start = 0;
\t\tif ((mask & 8) != 0) end = src.length;
\t\tSystem.arraycopy(src, start, dst, dstAt, end - start);
\t}
\tpublic static byte[] k(byte[] a, int from, int to) {
\t\treturn java.util.Arrays.copyOfRange(a, from, to);
\t}
\tpublic static byte[] r(byte[] a, byte[] b) {
\t\tbyte[] out = java.util.Arrays.copyOf(a, a.length + b.length);
\t\tSystem.arraycopy(b, 0, out, a.length, b.length);
\t\treturn out;
\t}
}
""",
    "mm8/n0.java": """package mm8;
public abstract class n0 {
\tpublic abstract int nextInt();
}
""",
    "in8/i.java": """package in8;
public final class i extends mm8.n0 {
\tpublic boolean c;
\tprivate int next;
\tprivate final int last;
\tpublic i(int first, int last) { this.next = first; this.last = last; this.c = first <= last; }
\tpublic int nextInt() { int v = next; c = v < last; next = v + 1; return v; }
}
""",
    "in8/r.java": """package in8;
public final class r {
\tpublic interface Range { mm8.n0 iterator(); }
\t/* until(from, to): from .. to - 1. */
\tpublic static Range s(int from, int to) { return () -> new i(from, to - 1); }
}
""",
    "bq8/b.java": """package bq8;
public final class b {
\tpublic static final java.nio.charset.Charset b = java.nio.charset.StandardCharsets.UTF_8;
}
""",
    "gy/n.java": """package gy;
public final class n {
\tpublic static void a(String why) { throw new IllegalStateException(why); }
}
""",
    "hs8/h.java": """package hs8;
public final class h {
	public static void a(String why) { throw new IllegalArgumentException(why); }
}
""",
    "ha/k.java": """package ha;
public final class k {
\tpublic static int a(byte[] a, int seed, int m) { return (seed + java.util.Arrays.hashCode(a)) * m; }
}
""",
    "z1/l3.java": """package z1;
public final class l3 {
\tpublic static String a(StringBuilder sb, String... rest) { for (String s : rest) sb.append(s); return sb.toString(); }
}
""",
    "m0/a.java": """package m0;
public final class a {
\tpublic static StringBuilder a(String... parts) { StringBuilder sb = new StringBuilder(); for (String s : parts) sb.append(s); return sb; }
}
""",
    "lm8/u.java": """package lm8;
public final class u {
\tprivate final cn8.a init;
\tprivate Object value;
\tprivate boolean done;
\tpublic u(cn8.a init) { this.init = init; }
\tpublic Object getValue() { if (!done) { value = init.invoke(); done = true; } return value; }
}
""",
    "cn8/a.java": """package cn8;
public interface a {
\tObject invoke();
}
""",
    "avernella/Shim.java": """package avernella;
public final class Shim {
\tpublic static java.security.MessageDigest sha256() {
\t\ttry { return java.security.MessageDigest.getInstance("SHA-256"); }
\t\tcatch (java.security.NoSuchAlgorithmException e) { throw new IllegalStateException(e); }
\t}
}
""",
}


def die(message):
    print(f"line_client_check: {message}", file=sys.stderr)
    sys.exit(2)


def replace(text, old, new, what):
    """One exact patch; a different LINE build fails loudly here."""
    if old not in text:
        die(f"this LINE build differs: no {what}")
    return text.replace(old, new, 1)


def find_xapk(given):
    if given:
        return Path(given)
    found = sorted(ROOT.glob("LINE_*.xapk"), key=lambda p: p.stat().st_mtime)
    if not found:
        die("no LINE_*.xapk in the repository; pass --xapk")
    return found[-1]


def media_dex(xapk):
    """The dex file of base.apk that holds the chunk digester."""
    with zipfile.ZipFile(xapk) as outer:
        base = outer.read("base.apk")
    with tempfile.TemporaryFile() as tmp:
        tmp.write(base)
        tmp.seek(0)
        with zipfile.ZipFile(tmp) as apk:
            for name in sorted(n for n in apk.namelist() if re.fullmatch(r"classes\d*\.dex", n)):
                data = apk.read(name)
                if CHUNK_MARKER in data:
                    return name, data
    die("no dex file in base.apk holds LINE's chunk digester")


def decompile(dex_name, data):
    digest = hashlib.sha256(data).hexdigest()[:16]
    out = WORK / f"jadx-{digest}"
    if (out / "sources").is_dir():
        return out / "sources"
    WORK.mkdir(parents=True, exist_ok=True)
    dex = WORK / f"{digest}.dex"
    dex.write_bytes(data)
    print(f"decompiling {dex_name} with jadx (a few minutes, once)...")
    subprocess.run(["jadx", "-q", "--no-res", "--show-bad-code", "-j", "8",
                    "-d", str(out), str(dex)], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if not (out / "sources").is_dir():
        die("jadx produced no sources")
    return out / "sources"


def find(sources, *markers):
    for path in sources.rglob("*.java"):
        text = path.read_text(errors="replace")
        if all(m in text for m in markers):
            return path
    die(f"no class with {markers!r}")


def class_name(sources, path):
    return ".".join(path.relative_to(sources).with_suffix("").parts)


def build(sources):
    digest_src = find(sources, CHUNK_MARKER.decode())
    keys_src = find(sources, "76 > mac.getMacLength() * 255", '"FileEncryption"')
    stream_src = find(sources, "this.d = j - 32;", "AES/CTR/NoPadding", "cipher.init(2,")
    stream_text = stream_src.read_text()
    base = re.search(r"class \w+ extends ([\w.]+) \{", stream_text).group(1)
    error = re.search(r"throw new ([\w.]+)\(null\);", stream_text).group(1)
    base_src = sources / (base.replace(".", "/") + ".java")
    error_src = sources / (error.replace(".", "/") + ".java")
    names = {
        "KEYS": class_name(sources, keys_src),
        "STREAM": class_name(sources, stream_src),
        "DIGEST": class_name(sources, digest_src),
        "ERROR": error,
    }
    keys_text = keys_src.read_text()
    factory = re.search(r"public static final class (\w+) \{", keys_text).group(1)
    names["FACTORY"] = f"{names['KEYS']}.{factory}"
    keys_cls = names["KEYS"].split(".")[-1]
    stream_cls = names["STREAM"].split(".")[-1]

    src = WORK / "src"
    shutil.rmtree(src, ignore_errors=True)
    for rel, text in STUBS.items():
        (src / rel).parent.mkdir(parents=True, exist_ok=True)
        (src / rel).write_text(text)

    def strip_kotlin(text):
        text = text.replace("import kotlin.Metadata;\n", "")
        return re.sub(r"^@Metadata\(.*\)\n", "", text, flags=re.M)

    # jadx drops the base class's constructor.
    base_text = strip_kotlin(base_src.read_text())
    base_cls = base.split(".")[-1]
    base_text = re.sub(rf"(public abstract class {base_cls} extends FilterOutputStream \{{)",
                       rf"\1\n    public {base_cls}(java.io.OutputStream out) {{ super(out); }}",
                       base_text, count=1)
    # A field named like the class hides the class name in static code.
    keys_text = replace(keys_text, "byte[] bArr4 = a.f;", f"byte[] bArr4 = {names['KEYS']}.f;", "salt default")
    keys_text = replace(keys_text, "bArr3 = a.f;", f"bArr3 = {names['KEYS']}.f;", "info default")
    keys_text = replace(keys_text, '"FileEncryption".getBytes(b.b)',
                        '"FileEncryption".getBytes(bq8.b.b)', "info string")
    # jadx merged other classes' lambdas into this one; keep its own case 0.
    stream_text = re.sub(r"new cn8\.a\(\) \{ // from class: [\w.$]+\n.*?\n        \}\);",
                         f"new cn8.a() {{ public Object invoke() {{ return {stream_cls}.this.c.doFinal(); }} }});",
                         stream_text, count=1, flags=re.S)
    if "return " + stream_cls + ".this.c.doFinal()" not in stream_text:
        die("this LINE build differs: no tag lambda")
    stream_text = replace(stream_text, "((FilterOutputStream) this).out", "this.out", "output field")
    stream_text = stream_text.replace("throws NoSuchAlgorithmException, IOException", "throws IOException")
    stream_text = re.sub(r"^import (lm8\.i0|sz4\.v1);\n", "", stream_text, flags=re.M)
    digest_text = digest_src.read_text()
    digest_text = replace(digest_text, 'MessageDigest.getInstance("SHA-256")',
                          "avernella.Shim.sha256()", "SHA-256 digest")
    digest_text = digest_text.replace(" throws NoSuchAlgorithmException", "")

    for path, text in ((keys_src, keys_text), (stream_src, stream_text),
                       (digest_src, digest_text), (base_src, base_text),
                       (error_src, strip_kotlin(error_src.read_text()))):
        out = src / path.relative_to(sources)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text)

    driver = (ROOT / "tests" / "line_client" / "LineVideoCheck.java").read_text()
    for key, value in names.items():
        driver = driver.replace(f"@{key}@", value)
    (src / "LineVideoCheck.java").write_text(driver)
    classes = WORK / "classes"
    shutil.rmtree(classes, ignore_errors=True)
    files = [str(p) for p in src.rglob("*.java")]
    run = subprocess.run(["javac", "-nowarn", "-proc:none", "-encoding", "UTF-8",
                          "-d", str(classes)] + files, capture_output=True, text=True)
    if run.returncode:
        print(run.stderr[-4000:], file=sys.stderr)
        die("LINE's media classes did not compile")
    print(f"LINE's media code: keys {names['KEYS']}, stream {names['STREAM']}, "
          f"digests {names['DIGEST']}")
    return classes


def make_clips(where):
    """A few formats, each in a codec LINE plays or one it must convert."""
    clips = []
    for name, size, video, audio in (
            ("phone.mp4", "1280x720", "libx264", "aac"),
            ("camera.mkv", "1280x720", "libx264", "aac"),
            ("screen.webm", "2560x1440", "libvpx-vp9", "libopus"),
            ("old.avi", "640x480", "mpeg4", "mp3"),
            ("iphone.mov", "1920x1080", "libx265", "aac")):
        path = where / name
        run = subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y",
                              "-f", "lavfi", "-i", f"testsrc2=size={size}:rate=30",
                              "-f", "lavfi", "-i", "sine=f=440:r=48000", "-t", "3",
                              "-c:v", video, "-pix_fmt", "yuv420p", "-c:a", audio,
                              str(path)], capture_output=True)
        if run.returncode == 0:
            clips.append(path)
        else:
            print(f"skip  {name}: this FFmpeg cannot make it")
    return clips


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--xapk")
    parser.add_argument("clips", nargs="*")
    args = parser.parse_args()
    for tool in ("jadx", "javac", "java", "ffmpeg"):
        if not shutil.which(tool):
            die(f"{tool} is not installed")
    test = ROOT / "build" / "test-media"
    if not test.exists():
        die("build build/test-media first (make build/test-media)")
    xapk = find_xapk(args.xapk)
    print(f"LINE XAPK: {xapk.name}")
    dex_name, data = media_dex(xapk)
    classes = build(decompile(dex_name, data))
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        clips = [Path(c).resolve() for c in args.clips] or make_clips(tmp)
        for clip in clips:
            out = tmp / ("export-" + clip.name)
            out.mkdir()
            env = dict(os.environ, AVERNELLA_VIDEO_SOURCE=str(clip),
                       AVERNELLA_VIDEO_EXPORT=str(out))
            sent = subprocess.run([str(test), "-p", "/media/export-video"],
                                  env=env, capture_output=True, text=True)
            print(f"\n== {clip.name}")
            if sent.returncode or not (out / "video").exists():
                print("FAIL  Avernella could not prepare it as a video:")
                print(sent.stdout[-1500:] + sent.stderr[-1500:])
                failed += 1
                continue
            checked = subprocess.run(["java", "-cp", str(classes), "LineVideoCheck", str(out)])
            if checked.returncode == 2:
                die("the harness disagrees with itself; see above")
            failed += checked.returncode != 0
    print(f"\n{len(clips) - failed} of {len(clips)} clip(s) pass LINE's checks")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
