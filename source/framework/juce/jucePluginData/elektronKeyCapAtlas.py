#!/usr/bin/env python3
"""Bake the MD/MM key caps into elektronKeyCapAtlas.png: lit nine-patch tiles, one per plastic and state.

Each tile is a key's element box seen from straight above: a cap rising through a hole in the
panel. The cap is drafted like the real ones: its face is smaller than its base, so from
above its walls show all round, lit along the top and in shade along the bottom, and a rounded
shoulder turns them into the flat face. The scene is a height map lit the way
kit::PanelBaker lights the Reflecticon panels: soft shadows that widen with distance, occlusion in
the gaps, and its lamp's height, 51.2 degrees above the panel. The lamp stands 35
degrees left of straight up, though, not PanelBaker's 11.3: that is where the MD/MM knobs' shadows
already put it, and a light that comes from the top left gives each wall of a cap its own tone.
The lamp stands close, a hand's width away rather than at infinity, so a flat face shades from top
left to bottom right, as in photographs of the machines. The plastic is satin rather than matte: a
broad, weak sheen that brightens each face toward the lamp, and a reflection of a soft studio, bright
toward the lamp and dark away from it, that rises on the slopes, so the shoulders facing the lamp
catch a light rim. A face's colour is still the one elektron_panel.rcss gives a flat key: the
albedo is worked back from it, sheen taken off, which is why dark plastic can carry only a little
sheen. A held cap sinks and moves a little down the picture, into the hole's shade, where it
catches half the sheen.

The hole is the element: its edge is the element's edge, a gap clear of the cap all round. The gap
shows the cap's flange a little below the panel, in the cap's own plastic: in shadow under the
hole's far edges and beside the cap, and lit where the lamp reaches past the near edge, so the hole
reads as a hole rather than as an outline drawn round the cap. A tile is opaque over the hole and
clear outside it. The shadow the cap throws beyond the hole falls outside the element, where no
decorator can paint, so elektron_materials.rcss draws it with box-shadow (GPU renderers only), which
RmlUi clips to outside the element; --shadow prints the bake's, to fit that to, and --preview draws
each tile whole on the panel with its shadow, blended as the renderers blend. --gap and --depth try
other holes; the element's border-radius must follow the gap, as the bake prints.

Plain Python 3, no packages:
	python3 elektronKeyCapAtlas.py elektronKeyCapAtlas.png [--preview preview.png] [--shadow]
		[--azimuth degrees] [--elevation degrees] [--gap dp] [--depth mm]
"""
import math
import struct
import sys
import zlib

# ---- scale and nine-patch layout ----
DP_PER_MM = 3.4		# a 52 dp key is about the 15 mm of the real caps
OUT = 3				# atlas px per dp (resolution: 3x)
SS = 2				# samples per atlas px, each way
S = OUT * SS		# samples per dp
TILE = 40			# dp: one tile is an element box this size; the nine-patch stretches its middle
CORNER = 12			# dp: the nine-patch corner, wide enough for every corner effect
MARGIN = 9			# dp of panel baked round a tile, so shadows from outside it fall in
GAP_PX = 4			# atlas px between tiles

# ---- the lamp (PanelBaker::Light's height, ambient and soft shadows) ----
ELEVATION, AZIMUTH = 51.2, 35.0
AMBIENT, DIRECT, SOFT, AO_MM = 0.28, 0.85, 0.45, 1.1
LAMP_DISTANCE = 80.0	# dp from a tile's middle

# ---- the moulding (dp) ----
CAP_H = 2.2 * DP_PER_MM			# the face above the panel
HELD_DROP = 1.2 * DP_PER_MM		# how far a held cap sinks
HELD_SHIFT = 0.2 * DP_PER_MM	# and how far down the picture it moves
DRAFT = 2.6						# dp from the cap's base to its face, seen from above: wall and shoulder
WALL = 0.8						# the share of that the straight wall takes; the shoulder rounds the rest
GAP = 1.2						# between the cap's base and the hole's edge, which is the element's edge
DEPTH = 1.4 * DP_PER_MM			# from the panel's face down to the cap's flange, which the gap shows;
								# with the gap, PanelBaker's key hole: 0.35 mm round the cap, 1.4 mm deep
CAP_RADIUS = 5.0				# at the base; the face's corners are this less the draft; the hole's are
								# this plus the gap, and the element's border-radius must match them

PANEL = 0xd2d3ce

# plastics: (name, sheen strength, shininess, {state: face colour}). The face colour is what a flat
# face shows under the lamp; the albedo is worked back from it, the sheen taken off.
PLASTICS = [
	("Dark", 0.025, 8, {"": 0x2d302c, "Hover": 0x3a3d38, "Held": 0x1e201d}),
	("Light", 0.07, 6, {"": 0xdfded6, "Hover": 0xe9e8e1, "Held": 0xcfcec6}),
	("Record", 0.07, 6, {"": 0xcb4e3a, "Hover": 0xd45a45, "Held": 0xb5432f}),
]
HELD_SHEEN = 0.5	# the share of the sheen a held cap, down in the hole's shade, catches
RIM = 0.6			# the studio's reflection on a slope at right angles to the face
STATES = ["", "Hover", "Held"]


def s2l(c):
	c /= 255.0
	return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def l2s(v):
	v = min(max(v, 0.0), 1.0)
	v = v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
	return int(round(v * 255))


def lin(rgb):
	return (s2l(rgb >> 16 & 255), s2l(rgb >> 8 & 255), s2l(rgb & 255))


def sd_rr(x, y, cx, cy, hw, hh, r):
	qx, qy = abs(x - cx) - (hw - r), abs(y - cy) - (hh - r)
	return math.hypot(max(qx, 0.0), max(qy, 0.0)) + min(max(qx, qy), 0.0) - r


def smin(a, b, k):
	"""min(a, b) with the corner rounded over k."""
	h = max(k - abs(a - b), 0.0) / k
	return min(a, b) - h * h * k / 4


def profile(u):
	"""The cap's height, 0 at its base and 1 on its face, by u = 0 at the base to 1 where the face starts."""
	return smin(u / WALL, 1.0, 2 * (1 / WALL - 1))


def norm(v):
	l = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
	return (v[0] / l, v[1] / l, v[2] / l)


def set_lamp(elevation, azimuth):
	"""Point the lamp: degrees above the panel, and degrees left of straight up that it comes from."""
	global L, HV, LDX, LDY, TAN_E, K_FLAT
	e, a = math.radians(elevation), math.radians(azimuth)
	L = norm((-math.sin(a) * math.cos(e), -math.cos(a) * math.cos(e), math.sin(e)))	# toward the lamp; y runs down
	HV = norm((L[0], L[1], L[2] + 1))
	LDX, LDY = -math.sin(a), -math.cos(a)
	TAN_E = math.tan(e)
	K_FLAT = AMBIENT + DIRECT * L[2]


set_lamp(ELEVATION, AZIMUTH)


ON_PANEL, ON_FLANGE, ON_CAP = 0, 1, 2


def rim(nx, ny, nz):
	"""The soft studio reflected in a slope: bright toward the lamp, dark away from it, none on a flat face."""
	r = (2 * nz * nx, 2 * nz * ny, 2 * nz * nz - 1)
	toward = max(0.0, 0.5 + 0.5 * (r[0] * L[0] + r[1] * L[1] + r[2] * L[2]))
	return RIM * (1 - nz) * toward ** 6


def bake(held, plastic, face):
	"""One tile with its margin: returns (n, per-sample linear rgb and alpha lists, panel shadow lists)."""
	name, spec, shin, _ = plastic
	if held:
		spec *= HELD_SHEEN
	n = (TILE + 2 * MARGIN) * S
	o = MARGIN		# dp from the grid's edge to the tile's
	h = [0.0] * (n * n)
	kind = bytearray(n * n)	# ON_PANEL, ON_FLANGE (the hole's floor) or ON_CAP
	top = CAP_H - (HELD_DROP if held else 0.0)
	shift = HELD_SHIFT if held else 0.0
	c = TILE / 2
	for j in range(n):
		y = (j + 0.5) / S - o
		row = j * n
		for i in range(n):
			x = (i + 0.5) / S - o
			dc = sd_rr(x, y - shift, c, c, c - GAP, c - GAP, CAP_RADIUS)
			if dc < 0:
				# the cap above the panel; below it the cap's sides drop straight to its flange
				h[row + i] = top * profile(min(-dc / DRAFT, 1.0))
				kind[row + i] = ON_CAP
			elif sd_rr(x, y, c, c, c, c, CAP_RADIUS + GAP) < 0:
				h[row + i] = -DEPTH
				kind[row + i] = ON_FLANGE

	# occlusion in the gaps: the height blurred by two box passes
	br = max(2, round(AO_MM * DP_PER_MM * S))
	blur = h[:]
	tmp = [0.0] * (n * n)
	for _ in range(2):
		for j in range(n):
			row = j * n
			acc = sum(blur[row + min(max(k, 0), n - 1)] for k in range(-br, br + 1))
			for i in range(n):
				tmp[row + i] = acc / (2 * br + 1)
				acc += blur[row + min(i + br + 1, n - 1)] - blur[row + max(i - br, 0)]
		for i in range(n):
			acc = sum(tmp[min(max(k, 0), n - 1) * n + i] for k in range(-br, br + 1))
			for j in range(n):
				blur[j * n + i] = acc / (2 * br + 1)
				acc += tmp[min(j + br + 1, n - 1) * n + i] - tmp[max(j - br, 0) * n + i]

	# the march toward the lamp for the soft cast shadows
	st = 1.5	# samples per step
	steps = int(math.ceil((top + DEPTH) / TAN_E * S / st)) + 2
	march = []
	for k in range(1, steps + 1):
		d = k * st / S
		march.append((LDX * k * st, LDY * k * st, d * TAN_E, 1.0 / (SOFT * d + 0.06 * DP_PER_MM)))

	sp_face = spec * HV[2] ** shin
	albedo = tuple(max(0.0, (f - sp_face) / K_FLAT) for f in lin(face))

	lamp = (c + L[0] * LAMP_DISTANCE, c + L[1] * LAMP_DISTANCE, L[2] * LAMP_DISTANCE)
	rgb = [(0.0, 0.0, 0.0)] * (n * n)
	alpha = [0.0] * (n * n)
	shade = [0.0] * (n * n)
	for j in range(1, n - 1):
		row = j * n
		y = (j + 0.5) / S - o
		for i in range(1, n - 1):
			p = row + i
			hc = h[p]
			x = (i + 0.5) / S - o
			ld = norm((lamp[0] - x, lamp[1] - y, lamp[2] - hc))
			hv = norm((ld[0], ld[1], ld[2] + 1))
			m = kind[p]
			if m == ON_CAP:
				# the cap's slope, from its own samples only: its sides below the panel are sheer,
				# and seen from above they show no face
				hh = lambda q: h[q] if kind[q] == ON_CAP else hc
				nx = (hh(p - 1) - hh(p + 1)) * S * 0.5
				ny = (hh(p - n) - hh(p + n)) * S * 0.5
				nl = 1.0 / math.sqrt(nx * nx + ny * ny + 1)
				nx, ny, nz = nx * nl, ny * nl, nl
			else:
				nx, ny, nz = 0.0, 0.0, 1.0	# the panel and the flange are flat
			vis = 1.0
			if hc < top:
				fx, fy = i + 0.5, j + 0.5
				for dx, dy, dz, inv in march:
					rh = hc + dz
					if rh > top:
						break
					X, Y = int(fx + dx), int(fy + dy)
					if X < 0 or Y < 0 or X >= n or Y >= n:
						break
					v = 0.5 - (h[Y * n + X] - rh) * inv
					if v < vis:
						vis = v
						if vis <= 0:
							vis = 0.0
							break
			ao = min(max(1 - 0.42 * max(0.0, blur[p] - hc) / DP_PER_MM, 0.32), 1.0)
			ndl = max(0.0, nx * ld[0] + ny * ld[1] + nz * ld[2])
			ndh = max(0.0, nx * hv[0] + ny * hv[1] + nz * hv[2])
			k = AMBIENT * ao + DIRECT * ndl * vis
			if m == ON_PANEL:
				# the panel, all outside the element: only the shade the key throws on it, as black
				# over transparency, for the preview and the box-shadow fit
				shade[p] = max(0.0, 1 - k / (AMBIENT + DIRECT * ld[2]))
				continue
			sp = spec * ndh ** shin * vis * (0.4 + 0.6 * ao) + rim(nx, ny, nz) * (0.5 + 0.5 * ao)
			rgb[p] = (albedo[0] * k + sp, albedo[1] * k + sp, albedo[2] * k + sp)
			alpha[p] = 1.0
	return n, rgb, alpha, shade


def downsample(n, rgb, alpha, x0, y0, w, h):
	"""The tile's samples at (x0, y0) dp, w x h dp, averaged to atlas px: rows of straight-alpha RGBA bytes."""
	rows = []
	for J in range(h * OUT):
		row = bytearray()
		for I in range(w * OUT):
			r = g = b = a = 0.0
			for sj in range(SS):
				for si in range(SS):
					p = (int((y0 + MARGIN) * S) + J * SS + sj) * n + int((x0 + MARGIN) * S) + I * SS + si
					al = alpha[p]
					if al > 0:
						c = rgb[p]
						r += c[0] * al
						g += c[1] * al
						b += c[2] * al
						a += al
			if a > 0:
				row += bytes((l2s(r / a), l2s(g / a), l2s(b / a), int(round(a / (SS * SS) * 255))))
			else:
				row += b"\0\0\0\0"
		rows.append(row)
	return rows


def write_png(path, width, rows):
	raw = b"".join(b"\0" + bytes(r) for r in rows)

	def chunk(t, d):
		c = struct.pack(">I", len(d)) + t + d
		return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)

	with open(path, "wb") as f:
		f.write(b"\x89PNG\r\n\x1a\n")
		f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, len(rows), 8, 6, 0, 0, 0)))
		f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
		f.write(chunk(b"IEND", b""))


def main():
	args = sys.argv[1:]
	if not args or args[0].startswith("-"):
		sys.exit(__doc__)
	out = args[0]
	preview = args[args.index("--preview") + 1] if "--preview" in args else None
	opt = lambda name, default: float(args[args.index(name) + 1]) if name in args else default
	set_lamp(opt("--elevation", ELEVATION), opt("--azimuth", AZIMUTH))
	global GAP, DEPTH
	GAP = opt("--gap", GAP)
	DEPTH = opt("--depth", DEPTH / DP_PER_MM) * DP_PER_MM
	tiles = [(p, s) for p in PLASTICS for s in STATES]
	tp = TILE * OUT
	width = len(tiles) * (tp + GAP_PX) - GAP_PX
	atlas = [bytearray(width * 4) for _ in range(tp)]
	scenes = []
	for t, (plastic, state) in enumerate(tiles):
		n, rgb, alpha, shade = bake(state == "Held", plastic, plastic[3][state])
		rows = downsample(n, rgb, alpha, 0, 0, TILE, TILE)
		x0 = t * (tp + GAP_PX) * 4
		for j in range(tp):
			atlas[j][x0:x0 + tp * 4] = rows[j]
		if preview or "--shadow" in args:
			scenes.append((plastic[0] + state, n, rgb, [max(a, d) for a, d in zip(alpha, shade)]))
	write_png(out, width, atlas)

	print("border-radius of the keys: %.1fdp" % (CAP_RADIUS + GAP))
	print("@spritesheet rects (px at %dx):" % OUT)
	for t, (plastic, state) in enumerate(tiles):
		x = t * (tp + GAP_PX)
		nm = "elektronCap%s%s" % (plastic[0], state)
		print("\t%s: %dpx 0px %dpx %dpx;" % (nm, x, tp, tp))
		print("\t%sInner: %dpx %dpx %dpx %dpx;" % (nm, x + CORNER * OUT, CORNER * OUT, (TILE - 2 * CORNER) * OUT, (TILE - 2 * CORNER) * OUT))

	if "--shadow" in args:
		# the panel's shade beyond each edge of the element at its middle, by dp from the edge
		for name, n, rgb, alpha in scenes:
			if name not in ("Dark", "DarkHeld"):
				continue
			mid = (MARGIN + TILE // 2) * S + S // 2
			near, far = MARGIN * S, (MARGIN + TILE) * S
			for side, at in (("above", lambda k: (near - 1 - k) * n + mid), ("left", lambda k: mid * n + near - 1 - k),
					("below", lambda k: (far + k) * n + mid), ("right", lambda k: mid * n + far + k)):
				print("%s shade %s: %s" % (name, side, " ".join("%.2f" % alpha[at(d * S)] for d in range(MARGIN - 1))))

	if preview:
		# each scene whole, panel and its shade included, on the panel colour, side by side, blended
		# in sRGB as the renderers blend
		pw = (TILE + 2 * MARGIN) * OUT
		prow = [bytearray() for _ in range(pw)]
		pan = (PANEL >> 16 & 255, PANEL >> 8 & 255, PANEL & 255)
		for name, n, rgb, alpha in scenes:
			full = downsample(n, rgb, alpha, -MARGIN, -MARGIN, TILE + 2 * MARGIN, TILE + 2 * MARGIN)
			for j in range(pw):
				r = full[j]
				for i in range(pw):
					R, G, B, Al = r[4 * i:4 * i + 4]
					al = Al / 255.0
					prow[j] += bytes(int(round(v * al + pc * (1 - al))) for v, pc in zip((R, G, B), pan)) + b"\xff"
		write_png(preview, pw * len(scenes), prow)


if __name__ == "__main__":
	main()
