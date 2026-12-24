"""Draw PS5MKWii's icon, home-screen background and launch picture, and pack them for the PS5.

  python3 apps/mkwii/art/make_art.py       (needs Pillow, numpy and Chrome; run on the Mac, not in the container)

Everything is drawn here from plain shapes: a made-up go-kart on a made-up road at sunset. Nothing is taken from, traced
from or modelled on Nintendo's art, logos, characters or courses. Writes apps/mkwii/sce_sys/icon0.png and
pic0.dds.xz / pic1.dds.xz (scripts/build_full.sh unpacks them): 3840x2160 BC7, one level, the profile
the boilerplate's tools/validate-assets.sh asks for.
"""
import lzma
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, '..', 'sce_sys')
CHROME = '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'


def road(cx, horizon, bottom, top_half, bottom_half):
    """A straight road to the horizon with red and white kerbs, in perspective."""
    out = []

    def edge(y, k):
        t = (y - horizon) / (bottom - horizon)
        return cx + k * (top_half + (bottom_half - top_half) * t)

    def quad(y0, y1, a, b, fill):
        pts = [(edge(y0, a), y0), (edge(y0, b), y0), (edge(y1, b), y1), (edge(y1, a), y1)]
        out.append(f'<polygon points="{" ".join(f"{x:.1f},{y:.1f}" for x, y in pts)}" fill="{fill}"/>')

    quad(horizon, bottom, -1, 1, 'url(#asphalt)')
    # Stripes get longer towards the viewer: equal steps of 1/z.
    ys = [horizon + (bottom - horizon) / (1 + 0.23 * i) for i in range(260)]
    for i in range(len(ys) - 1):
        colour = '#e8452c' if i % 2 else '#fff3e2'
        quad(ys[i + 1], ys[i], -1.12, -1, colour)
        quad(ys[i + 1], ys[i], 1, 1.12, colour)
        if i % 2:
            quad(ys[i + 1], ys[i], -0.022, 0.022, '#ffd9a0')
    return ''.join(out)


def kart(x, y, s):
    """A go-kart from behind: x is its centre, y the ground, s its scale (about 400 units wide)."""
    def wheel(wx, w, h):
        treads = ''.join(f'<rect x="{wx - w / 2}" y="{-h + 14 + i * 21}" width="{w}" height="5" fill="#0b0d18"/>'
                         for i in range(int((h - 20) // 21) + 1))
        return (f'<rect x="{wx - w / 2}" y="{-h}" width="{w}" height="{h}" rx="20" fill="url(#tyre)"/>{treads}')
    return f'''<g transform="translate({x} {y}) scale({s})">
<ellipse cx="0" cy="2" rx="250" ry="20" fill="#05060f" opacity=".55"/>
{wheel(-128, 50, 92)}{wheel(128, 50, 92)}
<rect x="-160" y="-66" width="320" height="16" rx="8" fill="#454c6b"/>
<path d="M-118,-44 L-104,-118 Q-98,-138 -78,-138 L78,-138 Q98,-138 104,-118 L118,-44 Q118,-28 100,-28 L-100,-28 Q-118,-28 -118,-44Z" fill="url(#body)"/>
<path d="M-92,-120 L92,-120 L98,-96 L-98,-96Z" fill="#fff" opacity=".22"/>
<path d="M-62,-132 L-50,-208 Q-46,-226 -28,-226 L28,-226 Q46,-226 50,-208 L62,-132Z" fill="#1b2040"/>
<path d="M-46,-138 L-37,-198 Q-34,-210 -22,-210 L22,-210 Q34,-210 37,-198 L46,-138Z" fill="#2b3262"/>
<circle cx="0" cy="-84" r="31" fill="#fff6e8"/>
<g transform="translate(0 -84)">{checks(-16, -16, 8, 4, 4, '#1b2040')}</g>
<rect x="-86" y="-52" width="172" height="12" rx="6" fill="#1b2040"/>
<rect x="-104" y="-104" width="26" height="13" rx="6" fill="#ffdf7a"/><rect x="78" y="-104" width="26" height="13" rx="6" fill="#ffdf7a"/>
<circle cx="-54" cy="-30" r="12" fill="#6b7394"/><circle cx="-54" cy="-30" r="7" fill="#0b0d18"/>
<circle cx="54" cy="-30" r="12" fill="#6b7394"/><circle cx="54" cy="-30" r="7" fill="#0b0d18"/>
{wheel(-178, 74, 124)}{wheel(178, 74, 124)}
<rect x="-215" y="-118" width="8" height="100" rx="4" fill="#ff9a4a" opacity=".5"/>
<rect x="207" y="-118" width="8" height="100" rx="4" fill="#ff9a4a" opacity=".5"/></g>'''


def checks(x, y, cell, cols, rows, fill):
    return ''.join(f'<rect x="{x + c * cell}" y="{y + r * cell}" width="{cell}" height="{cell}" fill="{fill}"/>'
                   for r in range(rows) for c in range(cols) if (r + c) % 2 == 0)


def scene(w, h, cx, horizon, sun, kart_scale, kart_y, half, text=''):
    hills = lambda base, amp, step, phase: 'M0,{0} '.format(h) + ' '.join(
        f'L{x},{base - amp * (0.5 + 0.5 * np.sin(x / step + phase)) * (0.6 + 0.4 * np.sin(x / step / 2.7 + phase)):.1f}'
        for x in range(0, w + 21, 20)) + f' L{w},{h}Z'
    bands = ''.join(f'<rect x="{cx - sun}" y="{horizon - sun * f}" width="{sun * 2}" height="{sun * t}" fill="#ff5a4e"'
                    f' opacity=".38"/>' for f, t in ((.62, .03), (.48, .045), (.33, .06), (.17, .075)))
    return f'''<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}"><defs>
<linearGradient id="sky" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#14123a"/><stop offset=".45" stop-color="#5a2467"/><stop offset=".8" stop-color="#d9485b"/><stop offset="1" stop-color="#ff9a4a"/></linearGradient>
<linearGradient id="sun" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#ffe9a6"/><stop offset="1" stop-color="#ff9e42"/></linearGradient>
<radialGradient id="glow"><stop offset="0" stop-color="#ffc26b" stop-opacity=".75"/><stop offset="1" stop-color="#ffc26b" stop-opacity="0"/></radialGradient>
<linearGradient id="land" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#3a2560"/><stop offset="1" stop-color="#120f2e"/></linearGradient>
<linearGradient id="asphalt" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#8a5470"/><stop offset=".25" stop-color="#4a3a5e"/><stop offset="1" stop-color="#1f1d38"/></linearGradient>
<linearGradient id="body" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#2fd0c3"/><stop offset="1" stop-color="#0c7f92"/></linearGradient>
<linearGradient id="tyre" x1="0" y1="0" x2="1" y2="0"><stop offset="0" stop-color="#14172a"/><stop offset=".5" stop-color="#363c58"/><stop offset="1" stop-color="#14172a"/></linearGradient>
</defs><rect width="{w}" height="{h}" fill="#120f2e"/><rect width="{w}" height="{horizon + 2}" fill="url(#sky)"/>
<circle cx="{cx}" cy="{horizon}" r="{sun * 2.3}" fill="url(#glow)"/><circle cx="{cx}" cy="{horizon - sun * .28}" r="{sun}" fill="url(#sun)"/>{bands}
<path d="{hills(horizon + 4, h * .11, w * .061, 1.1)}" fill="#6b2f6e"/><path d="{hills(horizon + 6, h * .06, w * .037, 3.9)}" fill="#472a63"/>
<rect y="{horizon}" width="{w}" height="{h - horizon}" fill="url(#land)"/>
{road(cx, horizon, h, half * .035, half)}{kart(cx, kart_y, kart_scale)}{text}</svg>'''


def render(svg, w, h):
    with tempfile.TemporaryDirectory() as d:
        page, png = os.path.join(d, 'a.html'), os.path.join(d, 'a.png')
        with open(page, 'w') as f:
            f.write(f'<body style="margin:0;background:#120f2e">{svg}</body>')
        subprocess.run([CHROME, '--headless=new', f'--user-data-dir={d}/profile', '--hide-scrollbars', '--force-device-scale-factor=1',
                        f'--window-size={w},{h}', f'--screenshot={png}', 'file://' + page], check=True, capture_output=True, timeout=120)
        im = Image.open(png).convert('RGB')
        assert im.size == (w, h), im.size
        return im.copy()


WEIGHTS = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64], np.int32)


def bc7(image):
    """BC7 mode 6 (one line of 16 colours per 4x4 block, 8-bit ends): exact enough for flat shapes and gradients."""
    a = np.asarray(image, np.float32)
    h, w, _ = a.shape
    px = a.reshape(h // 4, 4, w // 4, 4, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 3)
    mean = px.mean(1, keepdims=True)
    d = px - mean
    cov = np.einsum('nki,nkj->nij', d, d)
    axis = np.linalg.eigh(cov)[1][:, :, 2]
    t = np.einsum('nki,ni->nk', d, axis)
    ends = np.stack([mean[:, 0] + axis * t.min(1)[:, None], mean[:, 0] + axis * t.max(1)[:, None]], 1).clip(0, 255)
    # 7 bits a channel and one shared low bit an end; alpha is 255, which needs that bit to be 1
    q = np.clip(np.rint((ends - 1) / 2), 0, 127).astype(np.int32)
    e = q * 2 + 1
    palette = ((64 - WEIGHTS)[None, :, None] * e[:, 0, None] + WEIGHTS[None, :, None] * e[:, 1, None] + 32) >> 6
    index = np.empty(px.shape[:2], np.int64)
    for s in range(0, len(px), 65536):
        diff = px[s:s + 65536, :, None] - palette[s:s + 65536, None]
        index[s:s + 65536] = (diff * diff).sum(3).argmin(2)
    swap = index[:, 0] >= 8     # the first pixel's top bit is not stored: it must be 0
    index[swap] = 15 - index[swap]
    q[swap] = q[swap][:, ::-1]
    lo = np.full(len(px), 1 << 6, np.uint64)
    at = 7
    for c in range(3):
        for end in range(2):
            lo |= q[:, end, c].astype(np.uint64) << np.uint64(at)
            at += 7
    lo |= np.uint64(127) << np.uint64(49) | np.uint64(127) << np.uint64(56) | np.uint64(1) << np.uint64(63)
    hi = np.ones(len(px), np.uint64)
    hi |= index[:, 0].astype(np.uint64) << np.uint64(1)
    for i in range(1, 16):
        hi |= index[:, i].astype(np.uint64) << np.uint64(4 * i)
    data = np.stack([lo, hi], 1).astype('<u8').tobytes()
    head = struct.pack('<31I', 124, 0x81007, h, w, len(data), 1, 1, *[0] * 11, 32, 4, 0x30315844, 0, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0)
    return b'DDS ' + head + struct.pack('<5I', 98, 3, 0, 1, 0) + data


def words(x, y, size, anchor):
    return (f'<text x="{x}" y="{y}" font-family="Avenir Next, Helvetica" font-weight="800" font-style="italic" font-size="{size}"'
            f' text-anchor="{anchor}" fill="#fff6e8" letter-spacing="{size * .01}">PS5MKWii</text>')


def main():
    preview = sys.argv[1] if len(sys.argv) > 1 else None
    icon = render(scene(1024, 1024, 512, 560, 270, 1.72, 930, 760), 1024, 1024).resize((512, 512), Image.LANCZOS)
    icon.save(os.path.join(OUT, 'icon0.png'), optimize=True)
    w, h = 3840, 2160
    flag = lambda x, y: checks(x, y, 34, 26, 3, '#fff6e8')
    pictures = {
        # The home screen puts its title and buttons over the left: the kart keeps to the right.
        'pic0': scene(w, h, 2720, 1180, 520, 2.6, 1960, 1500),
        'pic1': scene(w, h, 1920, 1240, 440, 2.5, 2010, 1500, words(1920, 420, 300, 'middle') + flag(1920 - 13 * 34, 510)),
    }
    for name, svg in pictures.items():
        im = render(svg, w, h)
        dds = bc7(im)
        with tempfile.NamedTemporaryFile(suffix='.dds') as f:   # read back by Pillow's own decoder
            f.write(dds)
            f.flush()
            back = np.asarray(Image.open(f.name).convert('RGB'), np.float32)
        mse = ((back - np.asarray(im, np.float32)) ** 2).mean()
        print(f'{name}: {len(dds)} bytes, {10 * np.log10(255 ** 2 / max(mse, 1e-9)):.1f} dB')
        with open(os.path.join(OUT, name + '.dds.xz'), 'wb') as f:
            f.write(lzma.compress(dds, preset=9))
        if preview:
            Image.fromarray(back.astype(np.uint8)).resize((1280, 720), Image.LANCZOS).save(os.path.join(preview, name + '.png'))


if __name__ == '__main__':
    main()
