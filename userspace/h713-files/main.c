// SPDX-License-Identifier: GPL-2.0
/*
 * h713-files - a file navigator for USB drives, opened from the launcher and driven by the remote (README.md).
 *
 * Level 0 lists the USB drives, below that come folders and media files. OK on a drive mounts it (read-only), OK on a folder goes
 * in, OK on a file plays it - and the files after it in the same folder - in h713-player.service (mpv under cage); Back there
 * brings this page back, on the same file. Back at the top ends with 0 and the launcher opens again, like the settings page.
 *
 * The wall (page.c), the remote (input.c) and the tools (backend.c) are h713-settings' own files, compiled in from there; this
 * file is the one that is new. The host's build (-DH713_TEST) reads keys as lines on stdin instead of the remote.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "settings.h"

/* The exit status says why the page ended, and h713-keys reads it (launcher.d/40-files.conf, `return = launcher`): the same
 * numbers as h713-settings. */
enum {
	EXIT_BACK = 0,		/* Back at the top: the launcher */
	EXIT_HOME = 10,		/* Home: everything closes, the mode is on the wall (page_exit = launcher: exit 0); also: the player was ended by somebody else */
	EXIT_POWER = 11,	/* Power: h713-power has the press */
	EXIT_IDLE = 12,		/* no key for --idle seconds (with page_exit = launcher: exit 0 instead) */
	EXIT_UNSEEN = 13,	/* the picture did not come back in time */
	EXIT_GONE = 14,		/* h713-osd does not answer */
	EXIT_SIGNAL = 15,	/* SIGTERM or SIGINT */
};

/* the page's geometry, in the 1080-line units of libh713osd */
#define ROW_X		118
#define ROW_W		1500
#define ROW_H		84
#define ROW_PITCH	96
#define ROW_Y0		200
#define ROWS_SHOWN	8
#define HEAD_BASE	124
#define HINT_BASE	1010
#define MAXDEPTH	24

enum { E_DEV, E_DIR, E_FILE };

struct entry {
	int kind;
	char name[256];		/* E_DEV: the block device's name (sda1); else the directory entry's */
	char label[320];	/* what the wall says */
};

struct level {
	char path[PATH_MAX + 512];	/* the directory; level 0 has none */
	struct entry *e;
	int n, sel, top;
};

struct dev {
	char name[40], label[160], fs[16];
	long long bytes, seq;			/* seq: the kernel's diskseq, 0 where it has none */
	bool mounted;
};

static struct level stack[MAXDEPTH];
static int depth;				/* levels open: 1 = the drives */
static struct dev devs[16];
static int ndevs;
static char note[400];				/* one line instead of the hint until the next key */

struct osd_canvas canvas;
static volatile sig_atomic_t quit;
/* keys.conf page_exit = launcher: Home (on the page and in the player) and a page left alone end in the launcher (exit 0, as Back at the top),
 * not on the mode below */
static bool page_to_launcher;
static volatile sig_atomic_t leave = EXIT_BACK;
static bool test;
static bool abandoned;				/* we leave while the player runs: its files stay mounted */

static const char *P_SYS, *P_DEV, *P_PROC, *P_RUN, *P_MNT, *P_MOUNT, *P_UMOUNT, *P_SYSTEMCTL, *P_ENDED, *P_UNIT;

static const char *env(const char *name, const char *def)
{
	const char *e = getenv(name);

	return e && *e ? e : def;
}

/* --- small helpers ---------------------------------------------------------------------------------------------------- */

static int run_quiet(const char *const *argv)
{
	pid_t p = fork();
	int st;

	if (p < 0)
		return -1;
	if (!p) {
		int nul = open("/dev/null", O_RDWR);

		if (nul >= 0)
			dup2(nul, 0), dup2(nul, 1), dup2(nul, 2);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	while (waitpid(p, &st, 0) < 0 && errno == EINTR)
		;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool read_text(const char *path, char *out, size_t n)
{
	FILE *f = fopen(path, "r");

	if (!f)
		return false;
	if (!fgets(out, (int)n, f))
		out[0] = '\0';
	fclose(f);
	out[strcspn(out, "\n")] = '\0';
	return true;
}

/* the order of a file list: case does not matter, a run of digits counts as a number (Episode 2 before Episode 10) */
static int natcmp(const char *a, const char *b)
{
	while (*a && *b) {
		if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
			const char *ea = a, *eb = b;
			int la, lb;

			while (*a == '0')
				a++;
			while (*b == '0')
				b++;
			for (ea = a; isdigit((unsigned char)*ea); ea++)
				;
			for (eb = b; isdigit((unsigned char)*eb); eb++)
				;
			la = (int)(ea - a), lb = (int)(eb - b);
			if (la != lb)
				return la < lb ? -1 : 1;
			if (la && strncmp(a, b, (size_t)la))
				return strncmp(a, b, (size_t)la);
			a = ea, b = eb;
			continue;
		}
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return tolower((unsigned char)*a) < tolower((unsigned char)*b) ? -1 : 1;
		a++, b++;
	}
	return *a ? 1 : *b ? -1 : 0;
}

static int entry_cmp(const void *x, const void *y)
{
	const struct entry *a = x, *b = y;

	if (a->kind != b->kind)
		return a->kind == E_FILE ? 1 : -1;	/* folders before files; the drives stand alone */
	return natcmp(a->name, b->name);
}

static bool is_media(const char *name)
{
	static const char *const ext[] = {
		"mkv", "mp4", "m4v", "mov", "avi", "webm", "ts", "m2ts", "mts", "mpg", "mpeg", "vob", "wmv", "flv", "3gp", "ogv", "divx",
		"mp3", "flac", "ogg", "oga", "opus", "wav", "m4a", "aac", "wma", "ape", "mka", NULL,
	};
	const char *dot = strrchr(name, '.');

	if (!dot || !dot[1])
		return false;
	for (int i = 0; ext[i]; i++)
		if (!strcasecmp(dot + 1, ext[i]))
			return true;
	return false;
}

static void human_size(long long b, char *out, size_t n)
{
	if (b >= 1000000000000LL)
		snprintf(out, n, "%.1f TB", b / 1e12);
	else if (b >= 1000000000LL)
		snprintf(out, n, "%.1f GB", b / 1e9);
	else
		snprintf(out, n, "%lld MB", b / 1000000);
}

/* --- the drives ------------------------------------------------------------------------------------------------------- */

/* udev writes a label's odd bytes as \xNN in /dev/disk/by-label */
static void unescape(const char *in, char *out, size_t n)
{
	size_t o = 0;

	for (; *in && o + 1 < n; in++) {
		if (in[0] == '\\' && in[1] == 'x' && isxdigit((unsigned char)in[2]) && isxdigit((unsigned char)in[3])) {
			char hex[3] = { in[2], in[3], 0 };

			out[o++] = (char)strtol(hex, NULL, 16);
			in += 3;
		} else {
			out[o++] = *in;
		}
	}
	out[o] = '\0';
}

static void label_of(const char *name, char *out, size_t n)
{
	char dir[PATH_MAX];
	DIR *d;
	struct dirent *de;

	out[0] = '\0';
	snprintf(dir, sizeof(dir), "%s/disk/by-label", P_DEV);
	d = opendir(dir);
	if (!d)
		return;
	while ((de = readdir(d))) {
		char link[PATH_MAX + 300], tgt[PATH_MAX];
		ssize_t k;

		if (de->d_name[0] == '.')
			continue;
		snprintf(link, sizeof(link), "%s/%s", dir, de->d_name);
		k = readlink(link, tgt, sizeof(tgt) - 1);
		if (k <= 0)
			continue;
		tgt[k] = '\0';
		if (!strcmp(strrchr(tgt, '/') ? strrchr(tgt, '/') + 1 : tgt, name)) {
			unescape(de->d_name, out, n);
			break;
		}
	}
	closedir(d);
}

/* a block device that has partitions is not one itself: the partitions are the drives */
static bool has_partitions(const char *name)
{
	char dir[PATH_MAX], p[PATH_MAX + 300];
	DIR *d;
	struct dirent *de;
	bool any = false;

	snprintf(dir, sizeof(dir), "%s/class/block/%s", P_SYS, name);
	d = opendir(dir);
	if (!d)
		return false;
	while ((de = readdir(d)) && !any) {
		if (strncmp(de->d_name, name, strlen(name)))
			continue;
		snprintf(p, sizeof(p), "%s/%s/partition", dir, de->d_name);
		any = access(p, F_OK) == 0;
	}
	closedir(d);
	return any;
}

/* The kernel counts every disk it has seen (diskseq, since 5.15): a drive pulled out and another put in within one scan get the same
 * name, never the same number. A partition has it on its disk. 0 where the kernel has none. */
static long long dev_seq(const char *dir, const char *name)
{
	char p[PATH_MAX + 300], v[64];

	snprintf(p, sizeof(p), "%s/%s/diskseq", dir, name);
	if (!read_text(p, v, sizeof(v))) {
		snprintf(p, sizeof(p), "%s/%s/../diskseq", dir, name);
		if (!read_text(p, v, sizeof(v)))
			return 0;
	}
	return atoll(v);
}

/* the same drive as before: its name and, where the kernel counts, its number; without a number its size and label have to agree. A
 * stale mount is only carried over to a drive that is the same one - otherwise the page would list one stick and show another's files. */
static bool same_dev(const struct dev *a, const struct dev *b)
{
	if (strcmp(a->name, b->name))
		return false;
	if (a->seq || b->seq)
		return a->seq == b->seq;
	return a->bytes == b->bytes && !strcmp(a->label, b->label);
}

/* the USB drives, from the sysfs: a block device whose path runs through a "usb" bus. The mounted state is kept across a scan. */
static void scan_devs(void)
{
	struct dev old[16], found[16];
	char dir[PATH_MAX];
	int nold = ndevs, n = 0;
	DIR *d;
	struct dirent *de;

	memcpy(old, devs, sizeof(old));
	snprintf(dir, sizeof(dir), "%s/class/block", P_SYS);
	d = opendir(dir);
	while (d && (de = readdir(d)) && n < 16) {
		char p[PATH_MAX + 300], real[PATH_MAX], v[64];
		ssize_t k;
		struct dev *x = &found[n];

		if (de->d_name[0] == '.' || strlen(de->d_name) >= sizeof(x->name))
			continue;
		snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
		k = readlink(p, real, sizeof(real) - 1);
		if (k <= 0)
			continue;
		real[k] = '\0';
		if (!strstr(real, "/usb") || has_partitions(de->d_name))
			continue;
		memset(x, 0, sizeof(*x));
		snprintf(x->name, sizeof(x->name), "%s", de->d_name);
		snprintf(p, sizeof(p), "%s/%s/size", dir, de->d_name);
		if (read_text(p, v, sizeof(v)))
			x->bytes = atoll(v) * 512;
		if (x->bytes < 1000000)		/* a card reader with nothing in it */
			continue;
		label_of(de->d_name, x->label, sizeof(x->label));
		x->seq = dev_seq(dir, de->d_name);
		for (int i = 0; i < nold; i++)
			if (same_dev(&old[i], x))
				x->mounted = old[i].mounted, snprintf(x->fs, sizeof(x->fs), "%s", old[i].fs);
		n++;
	}
	if (d)
		closedir(d);
	/* a drive that was mounted and is gone - or replaced by another under the same name: its mount is a stale one, let it go */
	for (int i = 0; i < nold; i++) {
		bool there = false;

		for (int j = 0; j < n; j++)
			there |= same_dev(&old[i], &found[j]);
		if (!there && old[i].mounted) {
			char m[PATH_MAX], *const a[] = { (char *)P_UMOUNT, "-l", m, NULL };

			snprintf(m, sizeof(m), "%s/%s", P_MNT, old[i].name);
			run_quiet((const char *const *)a);
			rmdir(m);
		}
	}
	memcpy(devs, found, sizeof(struct dev) * (size_t)n);
	ndevs = n;
}

static const char *dev_mnt(const struct dev *x)
{
	static char p[PATH_MAX];

	snprintf(p, sizeof(p), "%s/%s", P_MNT, x->name);
	return p;
}

/* read-only, and nothing on it runs; the file systems the kernel knows, in the order of how common they are on a stick. UTF-8 names
 * are asked for first; a kernel without that charset is tried again without: a name with a letter outside ASCII then shows wrong,
 * but the file plays. */
static bool mount_dev(struct dev *x)
{
	static const struct { const char *fs, *opts; bool charset; } want[] = {
		{ "vfat", "ro,nosuid,nodev,noexec,fmask=0133,dmask=0022,shortname=mixed", true },
		{ "exfat", "ro,nosuid,nodev,noexec,fmask=0133,dmask=0022", true },
		{ "ntfs3", "ro,nosuid,nodev,noexec,fmask=0133,dmask=0022", true },
		{ "ext4", "ro,nosuid,nodev,noexec,noload", false },
	};
	char fsl[4096] = "", devp[PATH_MAX], path[PATH_MAX], opt[300], line[128], pf[PATH_MAX];
	FILE *f;

	if (x->mounted)
		return true;
	snprintf(devp, sizeof(devp), "%s/%s", P_DEV, x->name);
	snprintf(path, sizeof(path), "%s", dev_mnt(x));
	mkdir(P_RUN, 0755);
	mkdir(P_MNT, 0755);
	mkdir(path, 0755);
	snprintf(pf, sizeof(pf), "%s/filesystems", P_PROC);
	f = fopen(pf, "r");
	while (f && fgets(line, sizeof(line), f))
		if (strlen(fsl) + strlen(line) < sizeof(fsl) - 1)
			strcat(fsl, line);
	if (f)
		fclose(f);
	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		char *hit = strstr(fsl, want[i].fs);

		if (!hit || (hit > fsl && hit[-1] != '\t' && hit[-1] != ' ') || (hit[strlen(want[i].fs)] != '\n' && hit[strlen(want[i].fs)] != '\0'))
			continue;
		for (int cs = want[i].charset; cs >= 0; cs--) {
			const char *argv[] = { P_MOUNT, "-t", want[i].fs, "-o", opt, devp, path, NULL };

			snprintf(opt, sizeof(opt), cs ? "%s,iocharset=utf8" : "%s", want[i].opts);
			if (!run_quiet(argv)) {
				x->mounted = true;
				snprintf(x->fs, sizeof(x->fs), "%s", want[i].fs);
				return true;
			}
		}
	}
	rmdir(path);
	return false;
}

static void umount_all(void)
{
	for (int i = 0; i < ndevs; i++)
		if (devs[i].mounted) {
			const char *a[] = { P_UMOUNT, dev_mnt(&devs[i]), NULL }, *l[] = { P_UMOUNT, "-l", dev_mnt(&devs[i]), NULL };

			if (run_quiet(a))
				run_quiet(l);
			rmdir(dev_mnt(&devs[i]));
			devs[i].mounted = false;
		}
}

/* --- the lists -------------------------------------------------------------------------------------------------------- */

static void free_level(struct level *l)
{
	free(l->e);
	memset(l, 0, sizeof(*l));
}

static void level_devs(struct level *l)
{
	char sz[24];

	free(l->e);
	l->e = calloc(ndevs ? (size_t)ndevs : 1, sizeof(struct entry));
	l->n = 0;
	for (int i = 0; l->e && i < ndevs; i++) {
		struct entry *e = &l->e[l->n++];

		e->kind = E_DEV;
		snprintf(e->name, sizeof(e->name), "%s", devs[i].name);
		human_size(devs[i].bytes, sz, sizeof(sz));
		if (*devs[i].label)
			snprintf(e->label, sizeof(e->label), "%s  \xc2\xb7  %s", devs[i].label, sz);
		else
			snprintf(e->label, sizeof(e->label), "USB drive %s  \xc2\xb7  %s", devs[i].name, sz);
	}
	if (l->sel >= l->n)
		l->sel = l->n ? l->n - 1 : 0;
}

static bool level_dir(struct level *l)
{
	DIR *d = opendir(l->path);
	struct dirent *de;
	size_t cap = 64;

	if (!d)
		return false;
	free(l->e);
	l->e = calloc(cap, sizeof(struct entry));
	l->n = 0;
	while (l->e && (de = readdir(d))) {
		char p[PATH_MAX + 1024];
		struct stat st;
		int kind;

		if (de->d_name[0] == '.' || strlen(de->d_name) >= sizeof(l->e[0].name) || !strcmp(de->d_name, "System Volume Information") ||
		    !strcmp(de->d_name, "lost+found") || !strcmp(de->d_name, "$RECYCLE.BIN"))
			continue;
		/* a name with a line break cannot be a line of the playlist, and a folder's would break the path of everything in it:
		 * not listed, as the other things that are no use here */
		if (strpbrk(de->d_name, "\n\r"))
			continue;
		if (de->d_type == DT_DIR || de->d_type == DT_REG) {	/* the directory entry says it: no stat() per name on a slow FAT stick */
			kind = de->d_type == DT_DIR ? E_DIR : is_media(de->d_name) ? E_FILE : -1;
		} else {		/* DT_UNKNOWN or a link: ask */
			snprintf(p, sizeof(p), "%s/%s", l->path, de->d_name);
			if (stat(p, &st))
				continue;
			kind = S_ISDIR(st.st_mode) ? E_DIR : S_ISREG(st.st_mode) && is_media(de->d_name) ? E_FILE : -1;
		}
		if (kind < 0)
			continue;
		if ((size_t)l->n == cap) {
			struct entry *g = realloc(l->e, cap * 2 * sizeof(struct entry));

			if (!g)
				break;
			l->e = g, cap *= 2;
		}
		l->e[l->n].kind = kind;
		snprintf(l->e[l->n].name, sizeof(l->e[l->n].name), "%s", de->d_name);
		snprintf(l->e[l->n].label, sizeof(l->e[l->n].label), "%s", de->d_name);
		l->n++;
	}
	closedir(d);
	if (l->e)
		qsort(l->e, (size_t)l->n, sizeof(struct entry), entry_cmp);
	if (l->sel >= l->n)
		l->sel = l->n ? l->n - 1 : 0;
	return l->e != NULL;
}

static struct level *cur(void)
{
	return &stack[depth - 1];
}

/* the line over the list: the drive's label and the folders below it */
static void head_text(char *out, size_t n)
{
	const char *label = "USB drives";

	if (depth > 1) {
		const char *name = strrchr(stack[1].path, '/') + 1;

		label = name;
		for (int i = 0; i < ndevs; i++)
			if (!strcmp(devs[i].name, name) && *devs[i].label)
				label = devs[i].label;
	}
	snprintf(out, n, "%s", label);
	for (int i = 2; i < depth; i++) {
		size_t l = strlen(out);

		snprintf(out + l, n - l, " / %s", strrchr(stack[i].path, '/') + 1);
	}
}

/* --- the page --------------------------------------------------------------------------------------------------------- */

static double u_of(void)
{
	return canvas.h / 1080.0;
}

static void fill(int x, int y, int w, int h, uint32_t argb)
{
	int x1 = x + w > canvas.w ? canvas.w : x + w, y1 = y + h > canvas.h ? canvas.h : y + h;

	for (int j = y < 0 ? 0 : y; j < y1; j++)
		for (int i = x < 0 ? 0 : x; i < x1; i++)
			canvas.px[(size_t)j * canvas.stride + i] = argb;
}

static void row_box(int i, int box[4])
{
	double u = u_of();

	box[0] = (int)((ROW_X - 24) * u), box[1] = (int)((ROW_Y0 + i * ROW_PITCH - 6) * u);
	box[2] = (int)((ROW_W + 48) * u), box[3] = (int)((ROW_H + 12) * u);
}

static void draw_row(const struct level *l, int idx)
{
	int i = idx - l->top, box[4];
	struct osd_row r;

	row_box(i, box);
	fill(box[0], box[1], box[2], box[3], OSD_PAGE_GROUND);
	if (idx < 0 || idx >= l->n)
		return;
	r = (struct osd_row){ .icon = l->e[idx].kind == E_FILE ? OSD_ICON_FILM : l->e[idx].kind == E_DEV ? OSD_ICON_HDMI : OSD_ICON_DESK,
			      .label = l->e[idx].label, .selected = idx == l->sel, .x = ROW_X, .y = ROW_Y0 + i * ROW_PITCH, .w = ROW_W, .h = ROW_H };
	osd_draw_row(&canvas, &r, NULL);
}

static void draw_foot(void)
{
	double u = u_of();
	int y0 = (int)((HINT_BASE - 40) * u);

	fill(0, y0, canvas.w, canvas.h - y0, OSD_PAGE_GROUND);
	if (*note)
		osd_text(&canvas, note, 150 * u, HINT_BASE * u, 30 * u, 0xfafafa, 0.94f, 1600 * u);
	else
		osd_draw_hint(&canvas, 150, HINT_BASE, depth > 1 ? "select \xc2\xb7 OK open \xc2\xb7 BACK up" : "select \xc2\xb7 OK open \xc2\xb7 BACK close", 1);
}

static void draw_head(void)
{
	double u = u_of();
	char head[600], pos[32];
	const struct level *l = cur();

	fill(0, 0, canvas.w, (int)(190 * u), OSD_PAGE_GROUND);
	head_text(head, sizeof(head));
	osd_text(&canvas, head, 118 * u, HEAD_BASE * u, 46 * u, 0xfafafa, 0.94f, 1180 * u);
	if (l->n > ROWS_SHOWN) {
		double w;

		snprintf(pos, sizeof(pos), "%d / %d", l->sel + 1, l->n);
		w = osd_text_width(pos, 30 * u);
		osd_text(&canvas, pos, (ROW_X + ROW_W) * u - w, HEAD_BASE * u, 30 * u, 0xffffff, osd_dim, 0);
	}
}

static void draw_all(void)
{
	struct level *l = cur();
	double u = u_of();

	fill(0, 0, canvas.w, canvas.h, OSD_PAGE_GROUND);
	draw_head();
	for (int i = 0; i < ROWS_SHOWN && l->top + i < l->n; i++)
		draw_row(l, l->top + i);
	if (!l->n) {
		osd_text(&canvas, depth == 1 ? "No USB drive" : "Nothing to play here", ROW_X * u, 300 * u, 46 * u, 0xfafafa, 0.94f, 0);
		if (depth == 1)
			osd_text(&canvas, "Plug a drive into the USB port", ROW_X * u, 366 * u, 30 * u, 0xffffff, osd_dim, 0);
	}
	draw_foot();
}

static bool dirty_all;			/* draw everything and show the whole canvas */
static unsigned dirty_rows;		/* bitmap of the visible rows to show */
static bool dirty_foot, dirty_head;

static void select_to(int to)
{
	struct level *l = cur();
	int old = l->sel;

	if (!l->n)
		return;
	to = (to % l->n + l->n) % l->n;
	l->sel = to;
	if (to < l->top || to >= l->top + ROWS_SHOWN) {
		l->top = to < l->top ? to : to - ROWS_SHOWN + 1;
		if (l->top < 0)
			l->top = 0;
		draw_all();
		dirty_all = true;		/* the whole canvas is new: show it, or the wall stays as it was */
		return;
	}
	draw_row(l, old);
	draw_row(l, to);
	dirty_rows |= 1u << (old - l->top);
	dirty_rows |= 1u << (to - l->top);
	if (l->n > ROWS_SHOWN) {		/* the "n / total" counter in the header moves with the selection */
		draw_head();
		dirty_head = true;
	}
}

/* --- the way to the wall ---------------------------------------------------------------------------------------------- */

static void mark_all(void)
{
	dirty_all = true;
}

static int boxes_for_show(int box[][4])
{
	double u = u_of();
	int n = 0;

	if (dirty_all) {
		box[0][0] = 0, box[0][1] = 0, box[0][2] = canvas.w, box[0][3] = canvas.h;
		return 1;
	}
	for (int i = 0; i < ROWS_SHOWN; i++)
		if (dirty_rows & (1u << i))
			row_box(i, box[n++]);
	if (dirty_foot) {
		int y0 = (int)((HINT_BASE - 40) * u);

		box[n][0] = 0, box[n][1] = y0, box[n][2] = canvas.w, box[n][3] = canvas.h - y0, n++;
	}
	if (dirty_head) {
		box[n][0] = 0, box[n][1] = 0, box[n][2] = canvas.w, box[n][3] = (int)(190 * u), n++;
	}
	return n;
}

static void snap(const char *path)
{
	FILE *f = fopen(path, "wb");

	if (!f)
		return;
	fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", canvas.w, canvas.h);
	for (int y = 0; y < canvas.h; y++)
		for (int x = 0; x < canvas.w; x++) {
			uint32_t p = canvas.px[(size_t)y * canvas.stride + x];
			unsigned char b[4] = { (unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p, (unsigned char)(p >> 24) };

			fwrite(b, 1, 4, f);
		}
	fclose(f);
}

/* --- the player ------------------------------------------------------------------------------------------------------- */

static void touch_file(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);

	if (fd >= 0) {
		futimens(fd, NULL);
		close(fd);
	}
}

static void say_note(const char *fmt, const char *arg)
{
	snprintf(note, sizeof(note), fmt, arg ? arg : "");
	dirty_foot = true;
}

/* the playlist is the folder's media files from the chosen one on; the unit's wrapper (h713-player-run) reads the two files */
static bool write_playlist(const struct level *l, int sel)
{
	char p[PATH_MAX + 32];
	FILE *f;
	int idx = 0, start = 0;

	mkdir(P_RUN, 0755);
	snprintf(p, sizeof(p), "%s/play.m3u", P_RUN);
	f = fopen(p, "w");
	if (!f)
		return false;
	for (int i = 0; i < l->n; i++) {
		if (l->e[i].kind != E_FILE || strpbrk(l->e[i].name, "\n\r"))
			continue;
		if (i == sel)
			start = idx;
		fprintf(f, "%s/%s\n", l->path, l->e[i].name);
		idx++;
	}
	if (fclose(f))
		return false;
	snprintf(p, sizeof(p), "%s/start", P_RUN);
	f = fopen(p, "w");
	if (!f)
		return false;
	fprintf(f, "%d\n", start);
	return fclose(f) == 0;
}

/* 0: the player ended by itself (Back, or the end of the list) or could not play; 2: Home ended it; 1: somebody else ended it (the launcher chose
 * another mode, a sleep): nothing of ours is to come back; -1: we were asked to end while it ran */
static int play(const struct level *l, int sel, char *why, size_t whyn)
{
	char p[PATH_MAX + 32], code[32] = "";
	const char *argv[] = { P_SYSTEMCTL, "start", "--wait", P_UNIT, NULL };
	pid_t pid;
	int st;

	why[0] = '\0';
	if (!write_playlist(l, sel)) {
		snprintf(why, whyn, "Cannot write the playlist in %s", P_RUN);
		return 0;
	}
	snprintf(p, sizeof(p), "%s/last-exit", P_RUN);
	unlink(p);
	pid = fork();
	if (pid < 0)
		return 0;
	if (!pid) {
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	for (;;) {
		pid_t w = waitpid(pid, &st, WNOHANG);

		if (w == pid)
			break;
		if (quit) {
			abandoned = true;
			return -1;
		}
		usleep(100000);
	}
	if (!WIFEXITED(st) || WEXITSTATUS(st) == 127) {
		snprintf(why, whyn, "Cannot start the player");
		return 0;
	}
	/* the unit's ExecStopPost left mpv's exit status; no file: mpv was stopped from outside */
	if (!read_text(p, code, sizeof(code)))
		return 1;
	if (!strcmp(code, "0"))
		return 0;
	if (!strcmp(code, "8"))		/* the player's key map ends with 8 on Home: the same as Home on the page */
		return 2;
	/* mpv: 1 it could not start, 2 the files it was given could not be played, 3 some of them could not, others could */
	if (!strcmp(code, "1"))
		snprintf(why, whyn, "The player could not start");
	else if (!strcmp(code, "2"))
		snprintf(why, whyn, "Cannot play %s", l->e[sel].name);
	else if (!strcmp(code, "3"))
		snprintf(why, whyn, "Some of the files could not be played");
	else
		return 1;
	return 0;
}

/* page_close() ends the connection but keeps the mapping of the canvas; every playback closes and opens the page, so each would leave
 * one 1920x1080 mapping behind. page_open() maps the pitch times the height. */
static void drop_page(void)
{
	void *px = canvas.px;
	size_t len = (size_t)canvas.stride * 4 * (size_t)canvas.h;

	page_close();
	if (px && len)
		munmap(px, len);
	canvas.px = NULL;
}

/* the page comes back over what the player left: tried for a few seconds, h713-osd shows one page at a time and the picture needs a moment */
static bool reopen_page(void)
{
	for (int i = 0; i < 40 && !quit; i++) {
		if (!page_open(&canvas, env("H713_FILES_OSD", "/run/h713-osd/ctl")))
			return true;
		usleep(250000);
	}
	return false;
}

/* --- the keys --------------------------------------------------------------------------------------------------------- */

static void push_dev(struct entry *e)
{
	struct dev *x = NULL;

	for (int i = 0; i < ndevs; i++)
		if (!strcmp(devs[i].name, e->name))
			x = &devs[i];
	if (!x) {
		say_note("%s", "That drive is gone");
		return;
	}
	if (!mount_dev(x)) {
		say_note("Cannot read %s - a file system this image does not support?", *x->label ? x->label : x->name);
		return;
	}
	snprintf(stack[depth].path, sizeof(stack[depth].path), "%s", dev_mnt(x));
	stack[depth].sel = stack[depth].top = 0;
	if (!level_dir(&stack[depth])) {
		say_note("Cannot read %s", x->name);
		return;
	}
	depth++;
	mark_all();
}

static void push_dir(const struct entry *e)
{
	struct level *n;
	char base[PATH_MAX];

	if (depth >= MAXDEPTH) {
		say_note("%s", "That folder is too deep");
		return;
	}
	n = &stack[depth];
	snprintf(base, sizeof(base), "%s", cur()->path);
	if (strlen(base) + strlen(e->name) + 2 > sizeof(n->path)) {
		say_note("%s", "That path is too long");
		return;
	}
	snprintf(n->path, sizeof(n->path), "%s/%s", base, e->name);
	n->sel = n->top = 0;
	if (!level_dir(n)) {
		say_note("Cannot open %s", e->name);
		return;
	}
	depth++;
	mark_all();
}

static void pop(void)
{
	free_level(&stack[--depth]);
	if (depth == 1)
		level_devs(&stack[0]);
	mark_all();
}

/* The volume and mute keys, as h713-keys would act on them (this page holds the remote, so h713-keys sees nothing). A copy of the volume
 * and mute branches of rows_hotkey() in h713-settings/rows.c, which has more to do afterwards (the sound page); keep the two in step:
 * a step from keys.conf (volume_step, 1 to 20, 5 by default), and both volume keys lift a mute. */
static void hotkey(int k)
{
	char v[16], *at;
	int step = 5, cur_v, vol;

	if (k == KE_VOL_UP || k == KE_VOL_DOWN) {
		if (conf_get(etc("keys.conf"), "volume_step", v, sizeof(v)))
			step = atoi(v) < 1 ? 1 : atoi(v) > 20 ? 20 : atoi(v);
		tv("volume");
		at = strstr(reply, "ok volume ");
		cur_v = at ? atoi(at + 10) : 50;
		vol = cur_v + (k == KE_VOL_UP ? step : -step);
		tv("volume %d", vol < 0 ? 0 : vol > 100 ? 100 : vol);
		tv("mute off");
	} else if (k == KE_MUTE) {
		tv("mute");
		tv("mute %s", strncmp(reply, "ok mute on", 10) ? "on" : "off");
	}
}

static void ok(void)
{
	struct level *l = cur();
	struct entry *e;
	char why[320];
	int r;

	if (!l->n)
		return;
	e = &l->e[l->sel];
	if (e->kind == E_DEV) {
		push_dev(e);
	} else if (e->kind == E_DIR) {
		push_dir(e);
	} else {
		if (!test) {
			input_close();
			drop_page();
		}
		r = play(l, l->sel, why, sizeof(why));
		if (r < 0) {
			leave = EXIT_SIGNAL;
			return;
		}
		if (r == 2) {			/* Home in the player: the player is gone, and so is the page - Home as the page has it */
			touch_file(P_ENDED);
			leave = page_to_launcher ? EXIT_BACK : EXIT_HOME;
			quit = 1;
			return;
		}
		if (r > 0) {			/* the mode below was changed under the player: nothing of this page is to come back */
			/* a sleep ends the player the same way, and h713-sleep-post starts its unit again on the playlist: the drive stays
			 * mounted for it (a stale mount is let go at the next scan, or goes with the drive) */
			abandoned = true;
			leave = EXIT_HOME;
			quit = 1;
			return;
		}
		touch_file(P_ENDED);		/* the player ended with our say: h713-keys opens no launcher for it */
		if (!test) {
			if (!reopen_page() || !input_open()) {
				if (leave == EXIT_BACK) {		/* not when a signal ended the wait: that one has its own status */
					fprintf(stderr, "h713-files: the page did not come back\n");
					leave = EXIT_UNSEEN;
				}
				quit = 1;
				return;
			}
		}
		scan_devs();
		level_devs(&stack[0]);
		if (!level_dir(l)) {
			while (depth > 1)
				pop();
			say_note("%s", "The drive was removed");
		}
		if (*why)
			say_note("%s", why);
		mark_all();
	}
}

/* a drive as the scan tells it apart: name, kernel number and (with_label) label, so that a stick swapped for another under the same name is a change;
 * without the label it is the drive's identity: udev may give the label a moment after the drive is there, and that is not another drive */
static void dev_sig(const struct dev *x, char *out, size_t n, bool with_label)
{
	snprintf(out, n, "%.39s:%lld:%.159s,", x->name, x->seq, with_label ? x->label : "");
}

static bool rescan(void)
{
	char before[2048] = "", after[2048] = "", before_id[2048] = "", sig[300];

	for (int i = 0; i < ndevs; i++) {
		dev_sig(&devs[i], sig, sizeof(sig), true), strncat(before, sig, sizeof(before) - strlen(before) - 1);
		dev_sig(&devs[i], sig, sizeof(sig), false), strncat(before_id, sig, sizeof(before_id) - strlen(before_id) - 1);
	}
	scan_devs();
	for (int i = 0; i < ndevs; i++)
		dev_sig(&devs[i], sig, sizeof(sig), true), strncat(after, sig, sizeof(after) - strlen(after) - 1);
	if (!strcmp(before, after))
		return false;
	if (depth > 1) {		/* the drive we are in: still there, and the same one? (the label may have come since) */
		const char *name = strrchr(stack[1].path, '/') + 1;
		bool there = false;

		for (int i = 0; i < ndevs; i++) {
			dev_sig(&devs[i], sig, sizeof(sig), false);
			there |= !strcmp(devs[i].name, name) && strstr(before_id, sig);
		}
		if (!there) {
			while (depth > 1)
				pop();
			say_note("%s", "The drive was removed");
		}
	}
	if (depth == 1) {
		char keep[256] = "";

		if (stack[0].n)
			snprintf(keep, sizeof(keep), "%s", stack[0].e[stack[0].sel].name);
		level_devs(&stack[0]);
		for (int i = 0; *keep && i < stack[0].n; i++)
			if (!strcmp(stack[0].e[i].name, keep))
				stack[0].sel = i;
		stack[0].top = stack[0].sel >= ROWS_SHOWN ? stack[0].sel - ROWS_SHOWN + 1 : 0;
	}
	return true;
}

static void handle(int k)
{
	if (*note && k) {
		*note = '\0';
		dirty_foot = true;
	}
	if (k == KE_HOME && !page_to_launcher) {
		quit = 1;
		leave = EXIT_HOME;
		return;
	}
	if (k == KE_POWER) {
		quit = 1;
		leave = EXIT_POWER;
		if (!test) {
			input_close();
			input_power();
		}
		return;
	}
	if (k == KE_LAUNCHER || k == KE_HOME) {		/* Home with keys.conf page_exit = launcher is the launcher's key too */
		quit = 1;
		return;
	}
	if (k >= KE_VOL_UP) {
		hotkey(k);
		return;
	}
	switch (k) {
	case KE_UP:
		select_to(cur()->sel - 1);
		break;
	case KE_DOWN:
		select_to(cur()->sel + 1);
		break;
	case KE_OK:
	case KE_RIGHT:
		if (k == KE_OK || (cur()->n && cur()->e[cur()->sel].kind != E_FILE))
			ok();
		break;
	case KE_LEFT:
		if (depth > 1)
			pop();
		break;
	case KE_BACK:
		if (depth > 1)
			pop();
		else
			quit = 1;		/* Back at the top: exit 0, h713-keys opens the launcher again */
		break;
	}
}

/* --- the host's sink ---------------------------------------------------------------------------------------------------- */

#ifdef H713_TEST
static char ibuf[4096];
static size_t ilen;

static void dump(void)
{
	static const char *const kind[] = { "dev", "dir", "file" };
	struct level *l = cur();
	char head[600];

	head_text(head, sizeof(head));
	printf("depth %d head \"%s\" sel %d top %d note \"%s\"\n", depth, head, l->sel, l->top, note);
	for (int i = 0; i < l->n; i++)
		printf("  %s%s %s\n", i == l->sel ? "> " : "  ", kind[l->e[i].kind], l->e[i].label);
	printf("--\n");
	fflush(stdout);
}

/* a key as a line; "dump", "snap FILE", "sleep MS", "rescan" are the host tests' commands */
static int test_key(int ms)
{
	static const struct { const char *name; int key; } names[] = {
		{ "up", KE_UP }, { "down", KE_DOWN }, { "left", KE_LEFT }, { "right", KE_RIGHT }, { "ok", KE_OK }, { "back", KE_BACK },
		{ "launcher", KE_LAUNCHER }, { "home", KE_HOME }, { "power", KE_POWER }, { "volup", KE_VOL_UP }, { "voldown", KE_VOL_DOWN },
		{ "mute", KE_MUTE },
	};

	for (;;) {
		char *nl = memchr(ibuf, '\n', ilen), word[4096];
		struct pollfd p = { 0, POLLIN, 0 };

		if (quit)
			return KE_QUIT;
		if (!nl) {
			ssize_t got;

			if (poll(&p, 1, ms) <= 0)
				return KE_NONE;
			got = read(0, ibuf + ilen, sizeof(ibuf) - ilen - 1);
			if (got <= 0)
				return KE_QUIT;
			ilen += (size_t)got;
			continue;
		}
		*nl = '\0';
		snprintf(word, sizeof(word), "%s", ibuf);
		memmove(ibuf, nl + 1, ilen - (size_t)(nl + 1 - ibuf));
		ilen -= (size_t)(nl + 1 - ibuf);
		if (!strcmp(word, "dump")) {
			dump();
		} else if (!strncmp(word, "snap ", 5)) {
			snap(word + 5);
		} else if (!strncmp(word, "sleep ", 6)) {
			usleep((useconds_t)atoi(word + 6) * 1000);
		} else if (!strcmp(word, "rescan")) {
			if (rescan())
				mark_all();
		} else {
			for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
				if (!strcmp(word, names[i].name))
					return names[i].key;
		}
		if (dirty_all || dirty_foot || dirty_head || dirty_rows)
			return KE_CMD;
	}
}
#endif

static void on_term(int sig)
{
	(void)sig;
	leave = EXIT_SIGNAL;
	quit = 1;
}

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void flush_page(double *unseen_since)
{
	int box[8][4], n, shown = 1;

	if (!canvas.px)			/* the page was let go for the player and did not come back: nothing to draw on */
		return;
	if (dirty_all) {
		draw_all();
	} else {
		if (dirty_foot)
			draw_foot();
		if (dirty_head)
			draw_head();
	}
	n = boxes_for_show(box);
	dirty_all = dirty_foot = dirty_head = false;
	dirty_rows = 0;
	if (test)
		return;
	for (int i = 0; i < n && shown >= 0; i++) {
		int s = page_show(box[i]);

		shown = s < 0 ? s : shown && s;
	}
	if (shown < 0) {
		fprintf(stderr, "h713-files: h713-osd does not answer -- closing\n");
		leave = EXIT_GONE;
		quit = 1;
	} else if (!shown && !*unseen_since) {
		*unseen_since = now_ms();
	} else if (shown) {
		*unseen_since = 0;
	}
}

int main(int argc, char **argv)
{
	int w = 1920, h = 1080, idle = atoi(env("H713_FILES_IDLE", "300")), patience = atoi(env("H713_FILES_PATIENCE", "10"));
	const char *font = env("H713_FILES_FONT", OSD_FONT), *snapdir = env("H713_FILES_SNAP", "");
	double unseen_since = 0;
	struct timespec last;
	int snapn = 0;
	char val[32];
	double x;

	P_SYS = env("H713_FILES_SYS", "/sys");
	P_DEV = env("H713_FILES_DEV", "/dev");
	P_PROC = env("H713_FILES_PROC", "/proc");
	P_RUN = env("H713_FILES_RUN", "/run/h713-files");
	P_MOUNT = env("H713_FILES_MOUNT", "mount");
	P_UMOUNT = env("H713_FILES_UMOUNT", "umount");
	P_SYSTEMCTL = env("H713_FILES_SYSTEMCTL", "systemctl");
	P_ENDED = env("H713_FILES_ENDED", "/run/h713-mode.ended");
	P_UNIT = env("H713_FILES_UNIT", "h713-player.service");
	{
		static char mnt[PATH_MAX];

		snprintf(mnt, sizeof(mnt), "%s/mnt", P_RUN);
		P_MNT = mnt;
	}
	p_tv = env("H713_SETTINGS_TV", "/run/h713-tv/ctl");
	p_warp = env("H713_SETTINGS_WARP", "/run/h713-warp/ctl");
	p_etc = env("H713_SETTINGS_ETC", "/etc/h713");
	{
		char v[32];

		page_to_launcher = conf_get(etc("keys.conf"), "page_exit", v, sizeof(v)) && !strcmp(v, "launcher");
	}
	p_bin = env("H713_SETTINGS_BIN", "");
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--test")) {
#ifdef H713_TEST
			test = true;
#else
			fprintf(stderr, "h713-files: built without the test sink\n");
			return 2;
#endif
		} else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
			sscanf(argv[++i], "%dx%d", &w, &h);
		} else if (!strcmp(argv[i], "--font") && i + 1 < argc) {
			font = argv[++i];
		} else if (!strcmp(argv[i], "--idle") && i + 1 < argc) {
			idle = atoi(argv[++i]);
		} else {
			fprintf(stderr, "usage: h713-files [--idle SECONDS] [--font FILE] | --test [--size WxH]\n");
			return 2;
		}
	}
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);
	signal(SIGPIPE, SIG_IGN);
	if (osd_font_open(font)) {
		fprintf(stderr, "h713-files: font %s: not opened%s\n", font, test ? " - the page has no text" : " -- a page without words is not opened");
		if (!test)
			return 5;
	}
	if (test) {
		canvas.px = calloc((size_t)w * h, 4);
		canvas.w = canvas.stride = w;
		canvas.h = h;
		if (!canvas.px)
			return 1;
	} else {
		if (page_open(&canvas, env("H713_FILES_OSD", "/run/h713-osd/ctl")))
			return 3;
		if (!input_open()) {
			fprintf(stderr, "h713-files: no remote to hold -- not opened\n");
			page_close();
			return 4;
		}
	}
	if (conf_get(etc("osd.conf"), "dim", val, sizeof(val)) && (x = atof(val)) >= 0.3 && x <= 0.94)
		osd_dim = (float)x;

	scan_devs();
	depth = 1;
	level_devs(&stack[0]);
	/* one drive and nothing else to choose: go straight into it */
	if (stack[0].n == 1 && !*env("H713_FILES_NO_AUTO", ""))
		ok();
	mark_all();
	clock_gettime(CLOCK_MONOTONIC, &last);
	for (;;) {
		int k;

		if (dirty_all || dirty_foot || dirty_head || dirty_rows) {
			flush_page(&unseen_since);
			if (*snapdir) {
				char p[300];

				snprintf(p, sizeof(p), "%s/%04d.pam", snapdir, ++snapn);
				snap(p);
			}
		}
		if (quit)
			break;
#ifdef H713_TEST
		k = test ? test_key(1000) : input_key(1000);
#else
		k = input_key(1000);
#endif
		if (k == KE_QUIT)
			break;
		if (k && k != KE_CMD) {
			handle(k);
			/* after the key, not before: handle() can sit inside the player for a whole film, and that is not idle time */
			clock_gettime(CLOCK_MONOTONIC, &last);
		} else if (!k) {
			struct timespec t;

			if (rescan())
				mark_all();
			clock_gettime(CLOCK_MONOTONIC, &t);
			if (idle > 0 && !test && t.tv_sec - last.tv_sec >= idle) {
				fprintf(stderr, "h713-files: no key for %d s -- %s\n", idle, page_to_launcher ? "back to the launcher" : "closing");
				leave = page_to_launcher ? EXIT_BACK : EXIT_IDLE;
				break;
			}
		}
		if (unseen_since && now_ms() - unseen_since > patience * 1000) {
			fprintf(stderr, "h713-files: nothing can be seen for %d s -- closing\n", patience);
			leave = EXIT_UNSEEN;
			break;
		}
	}
	if (!abandoned)
		umount_all();
	if (!test) {
		input_close();
		if (leave == EXIT_BACK)
			page_handover();
		page_close();
	}
	return leave;
}
