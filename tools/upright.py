#!/usr/bin/env python3
"""Learns which way up letters stand and writes andromeda-preview/pdf/src/upright.bin, which scan.rs reads.

Sets words of many languages, taken from the translations of the programs on this computer, in many typefaces
(pango-view), spoils the pages the way scanners do, has scan.rs cut them into small pictures of letters
(andromeda-preview/pdf/examples/letters.rs) and learns from each picture and its overturned twin. Needs pango-view, cargo,
numpy, Pillow, the Noto fonts and translations of the languages below; what is not there is told and left out.

    tools/upright.py WORK_DIRECTORY [OUT]
"""
import collections
import gettext
import glob
import os
import random
import re
import subprocess
import sys
from multiprocessing.pool import Pool, ThreadPool

import numpy as np
from PIL import Image, ImageFilter

PLAIN = ["Noto Sans", "Noto Serif", "Liberation Serif", "Liberation Sans"]
# script: languages, typefaces, pages, letters that are learned from
SCRIPTS = {
    "latin": ("de fr es pt_BR it nl pl tr vi cs sv fi hu id ro", PLAIN + ["Liberation Mono", "Inter", "C059", "Nimbus Roman",
              "Nimbus Mono PS", "P052", "URW Bookman", "URW Gothic", "Z003", "DejaVu Sans"], 30, 20000),
    "digits": ("", PLAIN + ["Liberation Mono", "Inter", "C059", "Nimbus Roman"], 30, 10000),
    "cyrillic": ("ru uk bg sr", PLAIN, 10, 6000),
    "greek": ("el", PLAIN, 10, 6000),
    "devanagari": ("ne hi mr", ["Noto Sans Devanagari", "Noto Serif Devanagari"], 30, 16000),
    "arabic": ("ar fa ur", ["Noto Naskh Arabic", "Noto Sans Arabic", "Noto Kufi Arabic", "Noto Nastaliq Urdu"], 10, 6000),
    "hebrew": ("he", ["Noto Sans Hebrew", "Noto Serif Hebrew"], 10, 6000),
    "bengali": ("bn", ["Noto Sans Bengali", "Noto Serif Bengali"], 10, 6000),
    "tamil": ("ta", ["Noto Sans Tamil", "Noto Serif Tamil"], 10, 6000),
    "telugu": ("te", ["Noto Sans Telugu", "Noto Serif Telugu"], 10, 6000),
    "gujarati": ("gu", ["Noto Sans Gujarati", "Noto Serif Gujarati"], 10, 6000),
    "gurmukhi": ("pa", ["Noto Sans Gurmukhi", "Noto Serif Gurmukhi"], 10, 6000),
    "kannada": ("kn", ["Noto Sans Kannada", "Noto Serif Kannada"], 10, 6000),
    "malayalam": ("ml", ["Noto Sans Malayalam", "Noto Serif Malayalam"], 10, 6000),
    "oriya": ("or", ["Noto Sans Oriya"], 10, 6000),
    "sinhala": ("si", ["Noto Sans Sinhala", "Noto Serif Sinhala"], 10, 6000),
    "thai": ("th", ["Noto Sans Thai", "Noto Serif Thai", "Noto Looped Thai"], 10, 6000),
    "chinese-japanese": ("zh_CN ja zh_TW", ["Noto Sans CJK JP", "Noto Serif CJK JP", "Noto Sans CJK SC"], 10, 6000),
    "korean": ("ko", ["Noto Sans CJK KR", "Noto Serif CJK KR"], 10, 6000),
    "georgian": ("ka", ["Noto Sans Georgian", "Noto Serif Georgian"], 10, 6000),
    "armenian": ("hy", ["Noto Sans Armenian"], 10, 6000),
    "ethiopic": ("am", ["Noto Sans Ethiopic"], 10, 6000),
    "khmer": ("km", ["Noto Sans Khmer", "Noto Serif Khmer"], 10, 6000),
}
PIXELS, FEATURES, ROUNDS, SPOILED = 400, 48, 30, 3
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def words(language):
    out = set()
    for path in glob.glob(f"/usr/share/locale/{language}/LC_MESSAGES/*.mo"):
        try:
            with open(path, "rb") as file:
                catalog = gettext.GNUTranslations(file)._catalog
        except (OSError, ValueError, UnicodeError):
            continue
        out.update(v for k, v in catalog.items() if isinstance(v, str) and k and v != k and 3 < len(v) < 300)
    return sorted(out)


def number(r):
    n = r.randint(0, 10 ** r.randint(1, 5))
    return r.choice([f"{n}", f"{n:,}", f"{n / 7:.2f}", f"{n % 31}/{n % 12}/{n}", f"{n % 100}%", f"${n}", f"({n})", f"{n}-{n % 10}"])


def page(job):
    """A page of words as a picture."""
    path, wide, texts, font, style, size, seed = job
    r = random.Random(seed)
    text, long = "", 0
    while long < 2600:
        some = re.sub(r"[%<&\n].*", "", r.choice(texts))
        text += some + r.choice([", ", ". ", " ", f" {r.randint(1, 9999)} ", "\n" if r.random() < 0.2 else " "])
        long += max(len(some), 1) * (3 if wide else 1)
    with open(path + ".txt", "w") as file:
        file.write(text)
    subprocess.run(["pango-view", "-q", f"--font={font} {style} {size}", "--dpi=110", "--width=560", "--wrap=word-char",
                    "--margin=60", "-o", path + ".png", path + ".txt"], timeout=60, stderr=subprocess.DEVNULL, check=False)


def spoil(job):
    """The page as a scanner sees it: another size, a little lean, blur, noise, gray paper, at times only black and white."""
    source, target, seed = job
    r = random.Random(seed)
    with Image.open(source) as image:
        image = image.convert("RGBA")
    sheet = Image.new("RGB", image.size, "white")
    sheet.paste(image, mask=image.split()[3])
    w, h = image.size
    h = min(h, int(w * 1.5))
    long = r.uniform(1100, 2300) * max(h / w / 1.41, 0.6)
    image = sheet.convert("L").crop((0, 0, w, h)).resize((int(w * long / h), int(long)), Image.LANCZOS)
    image = image.rotate(r.gauss(0, 0.5), fillcolor=255, resample=Image.BICUBIC)
    if r.random() < 0.6:
        image = image.filter(ImageFilter.GaussianBlur(r.uniform(0.3, 1.3)))
    if r.random() < 0.25:
        image = image.filter(ImageFilter.MinFilter(3))
    black = r.uniform(0, 90)
    a = black + np.asarray(image).astype("f4") / 255 * (r.uniform(190, 255) - black)
    a += np.random.default_rng(seed).normal(0, r.uniform(0, 12), a.shape)
    if r.random() < 0.15:
        a = np.where(a > a.mean() * 0.75, 255, 0)
    image = Image.fromarray(np.clip(a, 0, 255).astype("u1"))
    # On an A4 sheet, as large as it takes.
    wide = max(image.width, int(image.height / 1.414))
    sheet = Image.new("RGB", (wide, int(wide * 1.414)), (min(int(a.max()), 255),) * 3)
    sheet.paste(image, (0, 0))
    sheet.save(target)


def learn(pages):
    """pages: script -> letters of each page. One layer of features, each seen on a letter and on its overturned twin."""
    rng = np.random.default_rng(0)
    taken, kept = [], {}
    for script, some in pages.items():
        kept[script] = np.concatenate(some[::9])
        rest = np.concatenate([x for i, x in enumerate(some) if i % 9])
        count = SCRIPTS[script][3]
        taken.append(rest[rng.choice(len(rest), count, replace=len(rest) < count)])
    x_all = np.concatenate(taken).astype("f4") / 255
    print(len(x_all), "letters")
    w1, b1 = rng.normal(0, 0.05, (PIXELS, FEATURES)).astype("f4"), np.zeros(FEATURES, "f4")
    w2 = rng.normal(0, 0.2, FEATURES).astype("f4")
    params = [w1, b1, w2]
    first, second = [np.zeros_like(p) for p in params], [np.zeros_like(p) for p in params]
    step, batch = 0, 512
    for turn in range(ROUNDS):
        rate = 2e-3 * (1 - turn / ROUNDS) + 1e-4
        order = rng.permutation(len(x_all))
        for i in range(0, len(order) - batch + 1, batch):
            x = np.clip(x_all[order[i:i + batch]] * rng.uniform(0.6, 1.3, (batch, 1)).astype("f4"), 0, 1)
            over = x[:, ::-1]
            h, g = np.tanh(x @ w1 + b1), np.tanh(over @ w1 + b1)
            d = (-1 / (1 + np.exp((h - g) @ w2)) / batch).astype("f4")
            dh, dg = d[:, None] * w2 * (1 - h * h), -d[:, None] * w2 * (1 - g * g)
            slopes = [x.T @ dh + over.T @ dg + 2e-5 * w1, dh.sum(0) + dg.sum(0), (h - g).T @ d + 1e-5 * w2]
            step += 1
            for p, m, v, s in zip(params, first, second, slopes):
                m *= 0.9
                m += 0.1 * s
                v *= 0.999
                v += 0.001 * s * s
                p -= rate * (m / (1 - 0.9**step)) / (np.sqrt(v / (1 - 0.999**step)) + 1e-7)
    for script, some in kept.items():
        x = some.astype("f4") / 255
        right = ((np.tanh(x @ w1 + b1) - np.tanh(x[:, ::-1] @ w1 + b1)) @ w2 > 0).mean()
        print(f"{script}: {right:.0%} of {len(x)} letters it has not seen, each alone")
    return w1, b1, w2


def main():
    work = os.path.abspath(sys.argv[1])
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "andromeda-preview/pdf/src/upright.bin")
    for part in ("pages", "scans", "letters"):
        os.makedirs(os.path.join(work, part), exist_ok=True)
    listed = subprocess.run(["fc-list", ":", "family"], capture_output=True, text=True, check=True).stdout
    here = {name.strip() for line in listed.splitlines() for name in line.split(",")}
    jobs, r = [], random.Random(1)
    for script, (languages, fonts, count, _) in SCRIPTS.items():
        texts = [some for some in map(words, languages.split()) if len(some) > 40]
        if script == "digits":
            texts = [[number(r) for _ in range(3000)]]
        fonts = [font for font in fonts if font in here]
        if not texts or not fonts:
            print("left out:", script, "" if texts else "no translations", "" if fonts else "no fonts")
            continue
        for i in range(count):
            jobs.append((os.path.join(work, "pages", f"{script}_{i:03}"), script in ("chinese-japanese", "korean"), r.choice(texts),
                         fonts[i % len(fonts)], r.choice(["", "", "Bold", "Italic"]), r.choice([8, 9, 10, 11, 12, 14, 18]), len(jobs)))
    ThreadPool(os.cpu_count()).map(page, jobs)
    made = [job[0] for job in jobs if os.path.exists(job[0] + ".png")]
    scans = [(f"{path}.png", os.path.join(work, "scans", f"{os.path.basename(path)}_{k}.ppm"), k * 100003 + i)
             for k in range(SPOILED) for i, path in enumerate(made)]
    with Pool() as pool:
        pool.map(spoil, scans)
    subprocess.run(["cargo", "build", "--release", "--example", "letters"], cwd=os.path.join(ROOT, "andromeda-preview/pdf"), check=True)
    target = os.environ.get("CARGO_TARGET_DIR", os.path.join(ROOT, "andromeda-preview/pdf/target"))
    pairs = [(scan[1], os.path.join(work, "letters", os.path.basename(scan[1])[:-4])) for scan in scans]

    def cut(some):
        subprocess.run([os.path.join(target, "release/examples/letters"), *[x for pair in some for x in pair]], check=True)

    ThreadPool(os.cpu_count()).map(cut, [pairs[i:i + 8] for i in range(0, len(pairs), 8)])
    rng, pages = np.random.default_rng(0), collections.defaultdict(list)
    for _, path in pairs:
        some = np.fromfile(path, "u1").reshape(-1, PIXELS)
        if len(some):
            pages[os.path.basename(path).split("_")[0]].append(some[rng.permutation(len(some))[:260]])
    w1, b1, w2 = learn(pages)
    scale = np.abs(w1).max() / 127
    with open(out, "wb") as file:
        file.write(np.array([scale], "<f4").tobytes() + b1.astype("<f4").tobytes() + w2.astype("<f4").tobytes())
        file.write(np.round(w1 / scale).astype("i1").T.tobytes())


if __name__ == "__main__":
    main()
