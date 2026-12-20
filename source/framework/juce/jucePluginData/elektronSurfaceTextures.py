#!/usr/bin/env python3
"""Make the MD/MM faceplates' surface textures: tileable grain laid over flat paint and plastic.

elektronAluminium.png is the faceplate's brushed aluminium: long streaks, one to a row of texels,
some lines that run the whole way, a few deeper scratches and a little large, soft unevenness.
elektronAluminiumSheen.png is the light on it, stretched over the whole faceplate: the broad sheen
that brushed metal shows across its brushing where a lamp's reflection lines up, and the dimming
away from the lamp. elektronPlasticGrain.png is the key caps' moulded satin finish, weaker than the
metal's. "blasted" makes a bead-blasted, anodised alternative: a fine, even grain and the odd
brighter fleck.

Each texture is a luminance deviation around zero, written as white where it lightens and black
where it darkens, with the alpha that moves a surface of sRGB value BASE by that much either way.
Laid over the paint with an image(... repeat) decorator, it leaves the average colour where it was,
so the faceplate keeps elektron_panel.rcss's colours with or without it. RmlUi repeats image files
but not sprites, and draws an image's pixel as a panel dp, so a texel is two screen pixels at the
usual scale: the grain is single texels, as fine as it can be. The noise is seeded, so a rerun
writes the same files.

Plain Python 3, no packages:
	python3 elektronSurfaceTextures.py aluminium elektronAluminium.png
	python3 elektronSurfaceTextures.py sheen elektronAluminiumSheen.png
	python3 elektronSurfaceTextures.py plastic elektronPlasticGrain.png
	python3 elektronSurfaceTextures.py blasted blasted.png
"""
import math, random, struct, sys, zlib

def gauss_noise(w, h, rnd):
	return [rnd.gauss(0.0, 1.0) for _ in range(w * h)]

def blur_x(a, w, h, r, passes):
	"""Circular box blur along x, repeated: the texture keeps tiling."""
	n = 2 * r + 1
	for _ in range(passes):
		out = [0.0] * (w * h)
		for y in range(h):
			row = y * w
			acc = sum(a[row + (k % w)] for k in range(-r, r + 1))
			for x in range(w):
				out[row + x] = acc / n
				acc += a[row + (x + r + 1) % w] - a[row + (x - r) % w]
		a = out
	return a

def blur_y(a, w, h, r, passes):
	n = 2 * r + 1
	for _ in range(passes):
		out = [0.0] * (w * h)
		for x in range(w):
			acc = sum(a[(k % h) * w + x] for k in range(-r, r + 1))
			for y in range(h):
				out[y * w + x] = acc / n
				acc += a[((y + r + 1) % h) * w + x] - a[((y - r) % h) * w + x]
		a = out
	return a

def soften(a, w, h):
	"""A 3x3 binomial blur, circular: takes the single-texel edge off white noise."""
	out = [0.0] * (w * h)
	k = ((1, 2, 1), (2, 4, 2), (1, 2, 1))
	for y in range(h):
		for x in range(w):
			s = 0.0
			for j in range(3):
				for i in range(3):
					s += k[j][i] * a[((y + j - 1) % h) * w + (x + i - 1) % w]
			out[y * w + x] = s / 16
	return out

def normalise(a):
	m = sum(a) / len(a)
	sd = math.sqrt(sum((v - m) ** 2 for v in a) / len(a)) or 1.0
	return [(v - m) / sd for v in a]

def mottle(w, h, rnd, cells):
	"""Large, soft unevenness: a few tiling waves with random phases."""
	waves = [(rnd.randint(1, cells), rnd.randint(-cells, cells), rnd.uniform(0, 2 * math.pi), rnd.uniform(0.5, 1.0)) for _ in range(10)]
	a = [0.0] * (w * h)
	for y in range(h):
		for x in range(w):
			a[y * w + x] = sum(amp * math.sin(2 * math.pi * (fx * x / w + fy * y / h) + ph) for fx, fy, ph, amp in waves)
	return normalise(a)

def brushed(w, h, rnd):
	"""Brushed metal: each row of texels its own long streak, some lines that run the whole way, a few
	deeper scratches and a little grain."""
	streak = normalise(blur_x(gauss_noise(w, h, rnd), w, h, 110, 3))
	line = [rnd.gauss(0.0, 1.0) for _ in range(h)]
	scratches = [0.0] * (w * h)
	for _ in range(w * h // 2500):
		y = rnd.randrange(h); x0 = rnd.randrange(w); length = rnd.randint(w // 8, w // 2); s = rnd.choice((-1, 1)) * rnd.uniform(1.5, 3.0)
		for k in range(length):
			t = k / length
			scratches[y * w + (x0 + k) % w] += s * math.sin(math.pi * t)
	grain = gauss_noise(w, h, rnd)
	return [0.8 * s + 0.35 * line[i // w] + 0.3 * c + 0.2 * g for i, (s, c, g) in enumerate(zip(streak, scratches, grain))]

def blasted(w, h, rnd):
	"""Bead-blasted, anodised metal: a fine, even grain and the odd brighter fleck."""
	grain = gauss_noise(w, h, rnd)
	fleck = [0.0] * (w * h)
	for _ in range(w * h // 400):
		fleck[rnd.randrange(w * h)] = rnd.uniform(1.5, 3.0)
	fleck = soften(fleck, w, h)
	return [g + f for g, f in zip(grain, fleck)]

def plastic(w, h, rnd):
	"""Moulded satin plastic: grain weaker than the metal's."""
	return gauss_noise(w, h, rnd)

def encode(d, base):
	"""d in sRGB units; white over BASE lifts it by alpha * (1 - BASE), black lowers it by alpha * BASE."""
	px = []
	for v in d:
		if v >= 0:
			a = min(1.0, v / (1.0 - base)); px.append((255, 255, 255, round(a * 255)))
		else:
			a = min(1.0, -v / base); px.append((0, 0, 0, round(a * 255)))
	return px

def write_png(path, w, h, px):
	raw = bytearray()
	for y in range(h):
		raw.append(0)
		for p in px[y * w:(y + 1) * w]:
			raw.extend(p)
	def chunk(t, data):
		return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data) & 0xffffffff)
	open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
		+ chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))

# The faceplate's light: brushed metal under a lamp shows a broad sheen across the brushing, where
# the lamp's reflection lines up, and dims away from the lamp. The lamp stands just above the
# panel's top edge, left of middle, so that from the panel's middle it comes from the top left as
# the key caps' lamp does (elektronKeyCapAtlas.py). Panel dp; x right, y down, z up.
PANEL_DP = (1100, 570)
LAMP_AT = (270.0, -115.0, 606.0)
ALPHA_ALONG, ALPHA_ACROSS = 0.10, 1.0	# the sheen's spread along the brushing and across it
SHEEN, FALLOFF = 0.045, 0.035			# sRGB units: the sheen at its brightest, the dimming across the panel


def sheen(w, h):
	"""The faceplate's light, w by h texels over the whole panel, as a deviation about its mean."""
	d = []
	for j in range(h):
		for i in range(w):
			x, y = (i + 0.5) / w * PANEL_DP[0], (j + 0.5) / h * PANEL_DP[1]
			lx, ly, lz = LAMP_AT[0] - x, LAMP_AT[1] - y, LAMP_AT[2]
			dist = math.sqrt(lx * lx + ly * ly + lz * lz)
			lx, ly, lz = lx / dist, ly / dist, lz / dist
			hx, hy, hz = lx, ly, lz + 1.0
			hl = math.sqrt(hx * hx + hy * hy + hz * hz)
			hx, hy, hz = hx / hl, hy / hl, hz / hl
			# brushed along x: the grooves tilt the surface across them, so the sheen spreads in y
			aniso = math.exp(-((hx / ALPHA_ALONG) ** 2 + (hy / ALPHA_ACROSS) ** 2) / (hz * hz))
			lit = lz * (LAMP_AT[2] / dist) ** 2 * 4	# cosine and the lamp's distance
			d.append((SHEEN * aniso, lit))
	lits = [l for _, l in d]
	lo, hi = min(lits), max(lits)
	v = [a + FALLOFF * ((l - lo) / (hi - lo) - 0.5) for a, l in d]
	m = sum(v) / len(v)
	return [x - m for x in v]


# kind: (make, width, height, BASE, strength and unevenness in sRGB units, seed)
KINDS = {
	"aluminium": (brushed, 1024, 256, 0.824, 0.009, 0.0025, 11),
	"plastic": (plastic, 256, 256, 0.5, 0.007, 0.0, 13),
	"blasted": (blasted, 512, 512, 0.824, 0.010, 0.003, 12),
}


def main():
	if len(sys.argv) == 3 and sys.argv[1] == "sheen":
		w, h = PANEL_DP[0] // 4, PANEL_DP[1] // 4
		write_png(sys.argv[2], w, h, encode(sheen(w, h), 0.824))
		return
	if len(sys.argv) != 3 or sys.argv[1] not in KINDS:
		sys.exit(__doc__)
	make, w, h, base, strength, uneven, seed = KINDS[sys.argv[1]]
	rnd = random.Random(seed)
	d = normalise(make(w, h, rnd))
	if uneven:
		m = mottle(w, h, rnd, 3)
		d = [v + uneven / strength * mv for v, mv in zip(d, m)]
	write_png(sys.argv[2], w, h, encode([strength * v for v in d], base))


if __name__ == "__main__":
	main()
