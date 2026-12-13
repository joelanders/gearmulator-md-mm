#!/usr/bin/env python3
"""Bake the MD/MM encoder caps into elektronKnobCapAtlas.png: the MASTER VOLUME cap's 48 frames and
the plain encoder cap, lit as elektronKeyCapAtlas.py lights the key caps.

A cap is seen from straight above: a flat face of satin plastic, a rounded shoulder and a skirt
that tapers out to the panel, knurled all round. From above the skirt shows as a thin ring, lit
along the top left and in shade along the bottom right, its ribs catching the light in turn. The
lamp, the plastic's sheen and the studio's rim reflection are the key caps', the lamp standing as
far from the cap's face as it stands from a key's. The skirt, steep, reflects the panel round the
cap instead: lit on the lamp's side, in the cap's own shadow on the other, so a dark cap on the pale
panel shows a paler edge, as the real ones do. The face's colour is the one the flat caps had;
the albedo is worked back from it. MASTER VOLUME's printed dot turns with the cap, from 135 degrees
left of straight up to 135 degrees right, over the frames; only its colour changes from frame to
frame, the light does not, so the lighting is worked out once.

A cap fills its frame: its shadow falls outside the element, where the stylesheets draw it with
box-shadow (GPU renderers only). The cap stands much taller than a key, so its shadow is
longer and softer.

Plain Python 3, no packages:
	python3 elektronKnobCapAtlas.py elektronKnobCapAtlas.png
"""
import math
import sys

import elektronKeyCapAtlas as cap

# ---- the encoder caps (dp) ----
DIAMETER = 46.0					# the element's: the skirt's foot
HEIGHT = 7.0 * cap.DP_PER_MM	# the face above the panel
SKIRT = 2.0						# how much of the skirt shows from above, all round
SHOULDER = 1.6					# the rounding from the face down to the skirt
RIBS, RIB_DEPTH = 72, 0.25		# the knurling: ribs round the skirt and how deep they are
FACE = 0x35363f					# what the face shows under the lamp
INK = 0xe9e8e1					# the printed dot's
DOT_AT, DOT_DIAMETER = 0.65, 2.4	# the dot's radius, as a share of the cap's, and its size in dp
FRAMES, SWEEP = 48, 270.0
SHEEN, SHININESS = cap.PLASTICS[0][1], cap.PLASTICS[0][2]	# the dark key caps' plastic
GLOSS = 0.22		# how much of a mirror's grazing reflection satin plastic keeps

OUT = 3		# atlas px per dp
SS = 2		# samples per atlas px, each way
COLUMNS = 7	# frames to an atlas row: the 48 dotted frames, then the plain cap

def ground(nx, ny, nz):
	"""What a slope reflects of the panel round the cap, per channel: the steep skirt, seen from
	above, looks down at the panel, lit on the lamp's side and in the cap's own shadow on the other."""
	r = (2 * nz * nx, 2 * nz * ny, 2 * nz * nz - 1)
	if r[2] >= 0:
		return (0.0, 0.0, 0.0)
	rl = math.hypot(r[0], r[1]) or 1.0
	toward = (r[0] * cap.L[0] + r[1] * cap.L[1]) / (rl * math.hypot(cap.L[0], cap.L[1]))
	t = min(max((toward + 0.6) / 0.9, 0.0), 1.0)
	lit = 0.1 + 0.9 * t * t * (3 - 2 * t)
	f = GLOSS * (1 - nz) ** 5 * -r[2]
	return tuple(f * v * (cap.AMBIENT + cap.DIRECT * cap.L[2] * lit) for v in cap.lin(cap.PANEL))


def body(n, s, diameter, height, skirt, shoulder, ribs, rib_depth):
	"""A cap's heights over n by n samples, s to a dp, and which samples it covers."""
	r0 = diameter / 2
	r_edge = r0 - skirt
	r_face = r_edge - shoulder
	c = diameter / 2
	h = [0.0] * (n * n)
	inside = bytearray(n * n)
	for j in range(n):
		y = (j + 0.5) / s - c
		for i in range(n):
			x = (i + 0.5) / s - c
			r = math.hypot(x, y)
			foot = r0 - rib_depth * (0.5 + 0.5 * math.cos(ribs * math.atan2(y, x)))
			if r <= r_face:
				z = height
			elif r <= r_edge:
				z = height - shoulder + math.sqrt(max(0.0, shoulder * shoulder - (r - r_face) ** 2))
			elif r <= foot:
				z = (height - shoulder) * (foot - r) / (foot - r_edge)
			else:
				continue
			h[j * n + i] = z
			inside[j * n + i] = 1
	return h, inside


def normal(h, inside, n, s, p):
	hc = h[p]
	hh = lambda q: h[q] if inside[q] else hc
	nx = (hh(p - 1) - hh(p + 1)) * s * 0.5
	ny = (hh(p - n) - hh(p + n)) * s * 0.5
	nl = 1.0 / math.sqrt(nx * nx + ny * ny + 1)
	return nx * nl, ny * nl, nl


def light_at(x, y, z, nrm, lamp, ao):
	"""(k, reflection per channel) at a point of the cap: k the diffuse light."""
	nx, ny, nz = nrm
	ld = cap.norm((lamp[0] - x, lamp[1] - y, lamp[2] - z))
	hv = cap.norm((ld[0], ld[1], ld[2] + 1))
	ndl = max(0.0, nx * ld[0] + ny * ld[1] + nz * ld[2])
	ndh = max(0.0, nx * hv[0] + ny * hv[1] + nz * hv[2])
	k = cap.AMBIENT * ao + cap.DIRECT * ndl
	sp = SHEEN * ndh ** SHININESS + cap.rim(nx, ny, nz) * (0.5 + 0.5 * ao)
	return k, tuple(sp + g * ao for g in ground(nx, ny, nz))


def albedos(c, height, lamp, *colours):
	"""The albedos, worked back from what the middle of the face shows."""
	ld = cap.norm((lamp[0] - c, lamp[1] - c, lamp[2] - height))
	hv = cap.norm((ld[0], ld[1], ld[2] + 1))
	k_flat = cap.AMBIENT + cap.DIRECT * ld[2]
	sp_flat = SHEEN * hv[2] ** SHININESS
	return [tuple(max(0.0, (v - sp_flat) / k_flat) for v in cap.lin(colour)) for colour in colours]


def foot_ao(z, height):
	"""A skirt's foot sits in the dark where it meets the panel."""
	return min(1.0, 0.45 + 0.55 * z / (0.25 * height))


def bake():
	"""The encoder cap's lighting: per sample, None outside it or (k, reflection per channel) with k
	the diffuse light; and the albedos."""
	n = int(round(DIAMETER * OUT)) * SS
	s = n / DIAMETER	# samples per dp
	c = DIAMETER / 2
	h, inside = body(n, s, DIAMETER, HEIGHT, SKIRT, SHOULDER, RIBS, RIB_DEPTH)
	lamp_d = cap.LAMP_DISTANCE
	lamp = (c + cap.L[0] * lamp_d, c + cap.L[1] * lamp_d, HEIGHT + cap.L[2] * lamp_d)
	light = [None] * (n * n)
	for j in range(1, n - 1):
		y = (j + 0.5) / s
		for i in range(1, n - 1):
			p = j * n + i
			if inside[p]:
				light[p] = light_at((i + 0.5) / s, y, h[p], normal(h, inside, n, s, p), lamp, foot_ao(h[p], HEIGHT))
	return (n, s, light) + tuple(albedos(c, HEIGHT, lamp, FACE, INK))


def pixel(light, n, J, I, alb_at=None, body_albedo=None):
	"""One atlas pixel's RGBA from its SS by SS samples."""
	acc = [0.0, 0.0, 0.0]
	cov = 0
	for j in range(J * SS, J * SS + SS):
		for i in range(I * SS, I * SS + SS):
			lt = light[j * n + i]
			if lt is None:
				continue
			k, sp = lt
			alb = alb_at(i, j) if alb_at else body_albedo
			for ch in range(3):
				acc[ch] += alb[ch] * k + sp[ch]
			cov += 1
	if not cov:
		return b"\0\0\0\0"
	return bytes(cap.l2s(v / cov) for v in acc) + bytes((round(255 * cov / (SS * SS)),))


def frame(n, s, light, body_albedo, ink, dot):
	"""One frame's rows of RGBA, the dot at the given angle (degrees right of straight up) or none."""
	c = DIAMETER / 2
	alb_at = None
	if dot is not None:
		a = math.radians(dot)
		dx, dy = c + math.sin(a) * DOT_AT * c, c - math.cos(a) * DOT_AT * c
		in_dot = lambda i, j: math.hypot((i + 0.5) / s - dx, (j + 0.5) / s - dy) <= DOT_DIAMETER / 2
		alb_at = lambda i, j: ink if in_dot(i, j) else body_albedo
	px = n // SS
	return [b"".join(pixel(light, n, J, I, alb_at, body_albedo) for I in range(px)) for J in range(px)]


def atlas(path, frames, fp, columns):
	rows_n = (len(frames) + columns - 1) // columns
	out = [bytearray(columns * fp * 4) for _ in range(rows_n * fp)]
	for f, rows in enumerate(frames):
		x0, y0 = (f % columns) * fp * 4, (f // columns) * fp
		for j, row in enumerate(rows):
			out[y0 + j][x0:x0 + fp * 4] = row
	cap.write_png(path, columns * fp, out)
	return lambda f: "%dpx %dpx %dpx %dpx" % ((f % columns) * fp, (f // columns) * fp, fp, fp)


def knobs(path):
	n, s, light, body_albedo, ink = bake()
	fp = n // SS
	frames = [frame(n, s, light, body_albedo, ink, -SWEEP / 2 + SWEEP * f / (FRAMES - 1)) for f in range(FRAMES)]
	frames.append(frame(n, s, light, body_albedo, ink, None))
	at = atlas(path, frames, fp, COLUMNS)
	print("@spritesheet rects (px at %dx):" % OUT)
	print("\telektronKnobBlank_000: %s;" % at(FRAMES))
	print("\telektronKnobBlank_001: %s;" % at(FRAMES))
	for f in range(FRAMES):
		print("\telektronKnob_%03d: %s;" % (f, at(f)))


def main():
	if len(sys.argv) != 2:
		sys.exit(__doc__)
	knobs(sys.argv[1])


if __name__ == "__main__":
	main()
