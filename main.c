// for strdup
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "dduphash.h"
#include <unistd.h>
#include <glib.h>

#include "format.h"

// if open flag for no atime impact is not defined, define it as no-op
#ifndef O_NOATIME
# define O_NOATIME 0
#endif

// the maximun path length, tweak if needed.
#define FILENAME_LENGTH 1024

// the buffer size for the hash of the first bytes: while most hard drives can
// read blocks of 512 bytes, most file systems have blocks of (at least)
// 4096 bytes 
#define HASH_BUFFER_SIZE 4096

// size of buffer for full compare. the bigger, the better.
#define COMPARE_BUFFER_SIZE (1024*1024)

// this structure contains all the file information we need.
struct filedata;
struct filedata {
	long long inode;		// inode number
	long long size;			// file size
	char *hashstart;			// hex sha256 of first 4 KiB
	char *name;			// file name
	struct filedata *equalto;	// this files is equal to referenced file
};

// Key for grouping files by size and optionally basename.
struct size_key {
	long long size;
	const char *name;	/* NULL means size-only grouping */
};

// Files grouped by the key, plus a hash table indexed by hash of first 4 KiB.
struct group_same_size {
	struct size_key key;
	GArray *arr;
	GHashTable *ht;
};

struct counters {
    unsigned int duplicates;  // files marked with equalto
    unsigned int candidates;  // files in multi-file hash buckets
};

enum eta_bucket {
    ETA_SMALL,
    ETA_MEDIUM,
    ETA_BIG,
    ETA_BUCKET_COUNT
};

struct eta_state {
    gint64 started;
    guint64 files_done[ETA_BUCKET_COUNT];
    guint64 candidates_done[ETA_BUCKET_COUNT];
    guint64 work_done[ETA_BUCKET_COUNT];
    gint64 time_done[ETA_BUCKET_COUNT];
    guint64 hash_left[ETA_BUCKET_COUNT];
    guint64 compare_left[ETA_BUCKET_COUNT];
};

// default formatting output
static char *output_format = "ln -f \"%quoted_equalto_name.\" \"%quoted_name.\" # %inode.\t%size.\t%hashstart.\n";

// how many records we got.
static unsigned long count;

// dump a simple status report
static int dostatus;

// from "man bash", QUOTING section:
//    Enclosing characters in double quotes preserves the literal value of all
//    characters within the quotes, with the exception of $, , \, and, when
//    history expansion is enabled, !. The  characters  $ and   retain their
//    special meaning within double quotes. The backslash retains its special
//    meaning only when followed by one of the following characters: $, , ", \,
//    or <newline>.  A double quote may be quoted within double quotes by
//    preceding it with a backslash. If enabled, history expansion will be
//    performed unless an !  appearing in double quotes is  escaped  using  a
//    backslash. The backslash preceding the !  is not removed.
static char *quote_filename(const char *name, char *outbuf, int buflen)
{
	int i = 0, j = 0;
	
	do {
		switch (name[i]) {
		    case '$': 
		    case '\\':
		    case '`':
			outbuf[j++] = '\\';
			break;
		}
		outbuf[j++] = name[i++];	
	} while (name[i] != '\0' && j < buflen - 2);
	
	if (name[i] != '\0') {
		fprintf(stderr, "output buffer too small to quote: %s.\n", name);
		return NULL;
	}
	outbuf[j] = '\0';
	return outbuf;
}

// do a full file compare, returns 1 if the file are identical, 0 if are different.
// this assumes that files are of same size. a safety check is done, but only
// after reading both files in full.
static int cmp_files(char *fn1, char *fn2)
{
	int f1, f2;
	char b1[COMPARE_BUFFER_SIZE];
	char b2[COMPARE_BUFFER_SIZE];
	int equal = 1;
	int l1, l2;
	
	f1 = open(fn1, O_RDONLY | O_NOATIME);
	if (f1 < 0) {
		perror("cmp_files(): something wrong opening file");
		fprintf(stderr, "file: %s.\n", fn1);
		return 0;
	}
	
	f2 = open(fn2, O_RDONLY | O_NOATIME);
	if (f2 < 0) {
		perror("cmp_files(): something wrong opening file");
		fprintf(stderr, "file: %s.\n", fn2);
		close(f1);
		return 0;
	}

	do {
		l1 = read(f1, b1, COMPARE_BUFFER_SIZE);
		l2 = read(f2, b2, COMPARE_BUFFER_SIZE);
		
		if (l1 != l2) {
			equal = 0;
			fprintf(stderr, "cmp_files(): something wrong: file sizes differ in %s and %s.\n", fn1, fn2);
			break;
		}
		
		if (memcmp(b1, b2, l1) != 0) {
			equal = 0;
			break;
		}
	} while (l1 > 0 && l2 > 0);
	
	close(f1);
	close(f2);
	
	return equal;
}

// calculate the hash of the first bytes of the file
static void calc_hash(struct filedata *fd)
{
	char buf[HASH_BUFFER_SIZE];
	char hex[256];		// any digest we support, as hex + NUL
	ssize_t bytes;

	int f = open(fd->name, O_RDONLY | O_NOATIME);
	if (f < 0) {
		perror("calc_hash(): something wrong opening file: ");
		fprintf(stderr, "file: %s.\n", fd->name);
		return;
	}

	bytes = read(f, buf, HASH_BUFFER_SIZE);
	close(f);
	if (bytes > 0 && dduphash_hex(buf, (size_t)bytes, hex, sizeof(hex)) >= 0)
		fd->hashstart = strdup(hex);
}

//			printf("ln -f \"%s\" \"%s\" # %lld\t%lld\t%s\n", 
//			       quote_filename(fd->equalto->name, outbuf, 2*FILENAME_LENGTH+2), 
//			       quote_filename(fd->name, outbuf, 2*FILENAME_LENGTH+2), 
//			       fd->inode, fd->size, fd->md5start);

static int copy_string(char *output, size_t size, const char *source, int doQuote)
{
	if (doQuote) {
		if (quote_filename(source, output, size) == NULL)
			return -1;
		return strlen(output);
	} else {
		size_t len = strlen(source);
		if (len >= size)
			return -1;
		strcpy(output, source);
		return len;
	}
}

static int copy_int(char *output, size_t size, long long value)
{
	int len = snprintf(output, size, "%lld", value);

	if (len < 0 || (size_t)len >= size)
		return -1;
	return len;
}

static int fdResolver(const char *name, char *output, size_t size, void *resolverData)
{
	struct filedata *fd = (struct filedata *)resolverData;
	const char *n = name;
	int doQuote = 0;

	if (strncmp(n, "quoted_", 7) == 0) {
		doQuote = 1;
		n += 7;
	}

	if (strncmp(n, "equalto_", 8) == 0) {
		fd = fd->equalto;
		n += 8;
	}

	if (strcmp(n, "name") == 0)
		return copy_string(output, size, fd->name, doQuote); 
	
	if (strcmp(n, "inode") == 0)
		return copy_int(output, size, fd->inode);
		
	if (strcmp(n, "size") == 0)
		return copy_int(output, size, fd->size);
	
	if (strcmp(n, "hashstart") == 0)
		return copy_string(output, size, fd->hashstart, doQuote); 

	fprintf(stderr, "ERROR: requested to resolve unknown name: \"%s\" (reduced to \"%s\")\n", name, n);

	return -1;
}

// callback called for every element in the hash table indexed by
// hash: if there is more than one file, checks if is really
// the same file. 
static void do_hashes(G_GNUC_UNUSED gpointer key, gpointer value, gpointer user_data)
{
	GArray *arr = (GArray *)value;
    struct counters *pcnts = user_data;
	
	if (arr->len < 2)
		return; // nothing to see here, move along...
	
    pcnts->candidates += arr->len;
	for (unsigned int i = 0; i < arr->len; i++)
	{
		struct filedata *fd1 = g_array_index(arr, struct filedata *, i);
		for (unsigned int j = i+1; j < arr->len; j++) 
		{
			struct filedata *fd2 = g_array_index(arr, struct filedata *, j);
			
			if (cmp_files(fd1->name, fd2->name))
			{
				// equals
				fd2->equalto = fd1;
                pcnts->duplicates++;
				break;
			}
		}
	}
	
	for (unsigned int i = 0; i < arr->len; i++)
	{
		struct filedata *fd = g_array_index(arr, struct filedata *, i);
		
		if (fd->equalto != NULL) {
			char output[10240];

			int len = vsnformat(output, 10240, output_format, fdResolver, fd);

			if (len < 0)
				printf("output too long...\n");
			else
				fputs(output, stdout);
		}
	}
}

// callback called for every element in the hash table indexed by file size.
// if there is more than one element, calculates the (partial) hash and
// fills the hash table indexed by hash. 
unsigned long int count_dumps, last_count_dumps;
static void dump_array(G_GNUC_UNUSED gpointer key, gpointer value, gpointer user_data)
{
    struct counters *ptotals = user_data;
	struct group_same_size *g = (struct group_same_size *)value;
	
	count_dumps++;
	if (g->arr->len < 2)
		return;  // nothing to see here, move along...
	
	g->ht = g_hash_table_new(g_str_hash, g_str_equal);
	for (unsigned int i = 0; i < g->arr->len; i++)
	{
		struct filedata *fd = &g_array_index(g->arr, struct filedata, i);
		calc_hash(fd);
		
		if (fd->hashstart != NULL) {
			GArray *arr = g_hash_table_lookup(g->ht, fd->hashstart);
			if (!arr)
			{
				arr = g_array_new(FALSE, FALSE, sizeof(struct filedata *));
				g_hash_table_insert(g->ht, fd->hashstart, arr);
			}
			g_array_append_val(arr, fd);
		}
	}
	
    if (dostatus) {
        guint s = g_hash_table_size(g->ht);
        fprintf(stderr, "diff starts %5u", s);
    }

    struct counters cnts = { .duplicates = 0, .candidates = 0 };
	g_hash_table_foreach(g->ht, do_hashes, &cnts);
    if (dostatus)
        fprintf(stderr, "\t duplicates %5u candidates %5u", cnts.duplicates, cnts.candidates);

    ptotals->duplicates += cnts.duplicates;
    ptotals->candidates += cnts.candidates;
}

static char *bname(char *name) {
	char *res = strrchr(name, '/');
	
	if (res) 
	    res++;
	else 
	    res = name;
	    
	return res;
}

static guint size_key_hash(gconstpointer p)
{
	const struct size_key *k = p;
	unsigned long long value = (unsigned long long)k->size;
	guint h = 5381;

	do {
		h = h * 33 + (guint)(value & 0xff);
		value >>= 8;
	} while (value != 0);

	if (k->name != NULL)
		h ^= g_str_hash(k->name);
	return h;
}

static gboolean size_key_equal(gconstpointer a, gconstpointer b)
{
	const struct size_key *ka = a;
	const struct size_key *kb = b;

	return ka->size == kb->size &&
	       g_strcmp0(ka->name, kb->name) == 0;
}

static gint compare_size_keys(gconstpointer a, gconstpointer b)
{
	const struct size_key *ka = *(const struct size_key **)a;
	const struct size_key *kb = *(const struct size_key **)b;

	if (ka->size < kb->size)
		return -1;
	if (ka->size > kb->size)
		return 1;
	return g_strcmp0(ka->name, kb->name);
}

static enum eta_bucket eta_bucket_for_size(long long size)
{
	if (size < HASH_BUFFER_SIZE)
		return ETA_SMALL;
	if (size < 1024 * 1024)
		return ETA_MEDIUM;
	return ETA_BIG;
}

/* Partial hashes read at most HASH_BUFFER_SIZE bytes per file. */
static guint64 eta_hash_work_for_group(const struct group_same_size *g)
{
	guint64 files = g->arr->len;
	guint64 size = (guint64)g->key.size;
	guint64 hashed = size < HASH_BUFFER_SIZE ? size : HASH_BUFFER_SIZE;

	return files + (files * hashed) / HASH_BUFFER_SIZE;
}

/* Comparison work is estimated from files in multi-file hash buckets. */
static guint64 eta_compare_work_for_files(guint64 files, long long size)
{
	return files + (files * (guint64)size) / HASH_BUFFER_SIZE;
}

static int eta_nearest_measured_bucket(const struct eta_state *eta, int bucket)
{
	int nearest = -1;

	for (int i = 0; i < ETA_BUCKET_COUNT; i++) {
		if (eta->time_done[i] <= 0)
			continue;
		if (nearest < 0 || abs(i - bucket) < abs(nearest - bucket))
			nearest = i;
	}
	return nearest;
}

static double eta_rate(const struct eta_state *eta, int bucket)
{
	int nearest = eta_nearest_measured_bucket(eta, bucket);

	if (nearest < 0)
		return 0;
	return eta->work_done[nearest] /
	       ((double)eta->time_done[nearest] / 1000000.0);
}

static double eta_candidate_ratio(const struct eta_state *eta, int bucket)
{
	int nearest = eta_nearest_measured_bucket(eta, bucket);

	if (nearest >= 0 && eta->files_done[nearest] > 0)
		return (double)eta->candidates_done[nearest] /
		       eta->files_done[nearest];
	return 1.0;
}

static void eta_print(const struct eta_state *eta)
{
	double seconds = 0;
	double elapsed = (g_get_monotonic_time() - eta->started) / 1000000.0;

	for (int i = 0; i < ETA_BUCKET_COUNT; i++) {
		double rate;
		double candidate_ratio;
		double remaining;

		if (eta->hash_left[i] == 0 && eta->compare_left[i] == 0)
			continue;
		rate = eta_rate(eta, i);
		if (rate <= 0) {
			fprintf(stderr, "\t elapsed %.1f s eta: collecting...\n", elapsed);
			return;
		}
		candidate_ratio = eta_candidate_ratio(eta, i);
		remaining = eta->hash_left[i] +
		            candidate_ratio * eta->compare_left[i];
		seconds += remaining / rate;
	}
	fprintf(stderr, "\t elapsed %.1f s eta ~ %.1f s\n", elapsed, seconds);
}

// how this works:
// - read file names from standard input
// - group files by size and optionally basename, skipping files with the same inode
// - when more than one file with the same size was found calculate the
//   hash of the first bytes, and create a hash table indexed by hash.
// - when more than one file with the same hash if found, do a full compare
//   to check if are really the same file.
int main(int argc, char **argv)
{
	char name[FILENAME_LENGTH];
	struct stat st;
	GHashTable *htInodes = g_hash_table_new(NULL, NULL);
	GHashTable *htSize = g_hash_table_new(size_key_hash, size_key_equal);
	struct filedata fd;
	int dogroupbyname = 0;
	struct eta_state eta = { 0 };
	(void)argc;
	eta.started = g_get_monotonic_time();

	for (char **a = (argv+1); *a != NULL; a++) {
		if (strcmp(*a, "-h") == 0) {
			printf ("usage:\n    ddup [-f formatstring] [-testformat] [-t] [-n]\n");
			printf ("            -t: output stats and ETA\n");
			printf ("            -n: check only for files with same name\n");
			return 0;
		}
		if (strcmp(*a, "-testformat") == 0) {
			testFormat(stdin);
			return 0;
		}
		if (strcmp(*a, "-f") == 0) {
			if (*(++a) == NULL) {
				fprintf(stderr, "ERROR: option '-f' must be followed by a format string.\n");
				return 1;
			}

			int len = strlen(*a);
			output_format = malloc(len + 2);
			strcpy(output_format, *a);
			output_format[len] = '\n';
			output_format[len+1] = '\0';
		}
		
		if (strcmp(*a, "-t") == 0)
		    dostatus = 1;
		if (strcmp(*a, "-n") == 0)
		    dogroupbyname = 1;
	}
	
	while (fgets(name, FILENAME_LENGTH, stdin)) {
		int len = strlen(name);
		if (len == 0) continue;
		if (name[len-1] != '\n')
		{
			fprintf(stderr, "skipping too long filename: %s\n", name);
			continue;
		}
		name[len-1] = '\0';
		if (lstat(name, &st) < 0)
		{
			perror("cannot stat file");
			fprintf(stderr, "file: %s\n", name);
			continue;
		}
		
		if (!S_ISREG(st.st_mode))
		{
			fprintf(stderr, "not a regular file: %s\n", name);
			continue;
		}
		
		if (st.st_size == 0)
			continue; // no zero length files
		
		if (g_hash_table_contains(htInodes, (gpointer)st.st_ino))
			continue; // this inode already exists
		
		g_hash_table_insert(htInodes, (gpointer)st.st_ino, NULL);
		
		fd.inode = (long long)st.st_ino;
		fd.size = (long long)st.st_size;
		fd.hashstart = NULL;
		fd.name = strdup(name);
		fd.equalto = NULL;
		const char *basename = NULL;
		
		if (dogroupbyname)
		    basename = bname(name);
		struct size_key lookup = {
			.size = fd.size,
			.name = basename
		};
		
		struct group_same_size *g = g_hash_table_lookup(htSize, &lookup);
		if (!g)
		{
			g = g_new0(struct group_same_size, 1);
			g->key.size = fd.size;
			g->key.name = basename != NULL ? g_strdup(basename) : NULL;
			g->arr = g_array_new(FALSE, FALSE, sizeof(struct filedata));
			g->ht = NULL;
			g_hash_table_insert(htSize, &g->key, g);
		}
		g_array_append_val(g->arr, fd);
		count++;
		
	}
	unsigned int ss = g_hash_table_size(htSize);
	fprintf(stderr, "DEBUG: hash: %s, done reading %lu files (hash table size %u), do dump...\n", dduphash_name(), count, ss);
	// dump
	count = ss;
    
    GPtrArray *l = g_hash_table_get_keys_as_ptr_array(htSize);
    if (dostatus)
        g_ptr_array_sort(l, &compare_size_keys);

    unsigned int work_groups = 0;
    if (dostatus) {
        for (unsigned int i = 0; i < l->len; i++) {
            gpointer val = g_hash_table_lookup(htSize, g_ptr_array_index(l, i));
            struct group_same_size *g = (struct group_same_size *)val;
            if (g->arr->len >= 2) {
                enum eta_bucket bucket = eta_bucket_for_size(g->key.size);

                work_groups++;
                eta.hash_left[bucket] += eta_hash_work_for_group(g);
                eta.compare_left[bucket] +=
                    eta_compare_work_for_files(g->arr->len, g->key.size);
            }
        }
    }

    unsigned int done_groups = 0;
    struct counters totals = { .duplicates = 0, .candidates = 0 };
    for (unsigned int i = 0; i < l->len; i++) {
        struct size_key *key = g_ptr_array_index(l, i);
        gpointer val = g_hash_table_lookup(htSize, key);
	    struct group_same_size *g = (struct group_same_size *)val;

        if (g->arr->len < 2)
            continue; // nothing to see here

        if (dostatus) {
            done_groups++;
            fprintf(stderr, "%8u/%u size %8lld (%5u): %s\t", done_groups, work_groups, key->size, g->arr->len, key->name != NULL ? key->name : "");
        }

        unsigned int candidates_before = totals.candidates;
        gint64 start = 0;
        if (dostatus)
            start = g_get_monotonic_time();
        dump_array(key, val, &totals);
        if (dostatus) {
            enum eta_bucket bucket = eta_bucket_for_size(g->key.size);
            guint64 hash_work = eta_hash_work_for_group(g);
            guint64 compare_work =
                eta_compare_work_for_files(g->arr->len, g->key.size);
            guint64 candidates = totals.candidates - candidates_before;
            gint64 elapsed = g_get_monotonic_time() - start;

            eta.files_done[bucket] += g->arr->len;
            eta.candidates_done[bucket] += candidates;
            eta.work_done[bucket] += hash_work +
                eta_compare_work_for_files(candidates, g->key.size);
            eta.time_done[bucket] += elapsed;
            eta.hash_left[bucket] -= hash_work;
            eta.compare_left[bucket] -= compare_work;

            fprintf(stderr, "\t totals: duplicates %5u candidates %5u", totals.duplicates, totals.candidates);
            eta_print(&eta);
        }
    }
	
	return 0;
}
