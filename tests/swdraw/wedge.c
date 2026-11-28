/* Show that one late vsync does not change the picture swdraw hashes.
 *
 * The core calls the video callback with a null frame when the EE has
 * not posted a vsync within a second, and presents that vsync on a later
 * retro_run. This runs one case plainly, then again while the EE thread
 * is held off the CPU for longer than that second, once the frame loop
 * has started. The two result lines have to match: the held run must
 * hash the same frame the plain run did, not the frame before it.
 *
 * Linux only. The EE is the other thread of the harness process; the
 * parked VU worker sits in an untimed futex and is left alone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <time.h>

static int read_line(const char* path, char* buf, size_t n)
{
	FILE* f;
	f = fopen(path, "r");
	if (!f)
		return 0;
	if (!fgets(buf, (int)n, f))
	{
		fclose(f);
		return 0;
	}
	fclose(f);
	return 1;
}

/* 0 running, 1 parsed, -1 unreadable. op and timeout are the futex
 * arguments; a parked wait has a null timeout. */
static int thread_futex(int pid, int tid, unsigned long* op, unsigned long* timeout)
{
	char path[64];
	char buf[256];
	char* p;
	char* end;
	unsigned long v[5];
	int i;
	sprintf(path, "/proc/%d/task/%d/syscall", pid, tid);
	if (!read_line(path, buf, sizeof buf))
		return -1;
	if (strncmp(buf, "running", 7) == 0)
		return 0;
	p = buf;
	for (i = 0; i < 5; i++)
	{
		v[i] = strtoul(p, &end, 0);
		if (end == p)
			return -1;
		p = end;
	}
	*op = v[2];
	*timeout = v[4];
	return 1;
}

/* Which non-main thread to hold.
 *
 * The parked VU worker is the thread in an untimed futex whose op is
 * 0x89 (FUTEX_WAIT_BITSET_PRIVATE): that is its idle park. Hold the
 * other non-main thread only once that worker is the only such park
 * and exactly one other thread is visible. A worker sampled while it
 * is running, with the EE blocked in the eventcount
 * (FUTEX_WAIT_PRIVATE, 128), must not be held: that leaves the EE
 * posting and the picture compare passes without a late vsync.
 * -1 means the sample does not say. */
static int pick_hold(int main_tid, const int* tid, const int* kind,
		const unsigned long* op, const unsigned long* timeout, int n)
{
	int i;
	int parked_n;
	int other;
	int other_n;
	parked_n = 0;
	other = -1;
	other_n = 0;
	for (i = 0; i < n; i++)
	{
		if (tid[i] == main_tid || kind[i] < 0)
			continue;
		if (kind[i] == 1 && op[i] == 0x89ul && timeout[i] == 0)
			parked_n++;
		else
		{
			other = tid[i];
			other_n++;
		}
	}
	if (parked_n == 1 && other_n == 1)
		return other;
	return -1;
}

static int find_ee(int pid)
{
	char path[64];
	DIR* d;
	struct dirent* e;
	int tid_a[32];
	int kind_a[32];
	unsigned long op_a[32];
	unsigned long timeout_a[32];
	int n;
	int tid;
	sprintf(path, "/proc/%d/task", pid);
	d = opendir(path);
	if (!d)
		return -1;
	n = 0;
	while ((e = readdir(d)) != NULL)
	{
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		if (n >= 32)
			break;
		tid = atoi(e->d_name);
		op_a[n] = 0;
		timeout_a[n] = 0;
		kind_a[n] = thread_futex(pid, tid, &op_a[n], &timeout_a[n]);
		tid_a[n] = tid;
		n++;
	}
	closedir(d);
	return pick_hold(pid, tid_a, kind_a, op_a, timeout_a, n);
}

/* Collect the stop, but do not wait forever if it never arrives. */
static int wait_stopped(int pid, int ee)
{
	int spins;
	int st;
	int r;
	struct timespec ts;
	for (spins = 0; spins < 200; spins++)
	{
		r = waitpid(ee, &st, __WALL | WNOHANG);
		if (r == ee)
		{
			if (WIFSTOPPED(st))
				return 1;
			return 0;
		}
		r = waitpid(pid, &st, __WALL | WNOHANG);
		if (r == pid && WIFSTOPPED(st))
			return 1;
		if (r == pid)
			return 0;
		ts.tv_sec = 0;
		ts.tv_nsec = 10000000L;
		nanosleep(&ts, NULL);
	}
	return 0;
}

static int hold_ee(int pid)
{
	int ee;
	struct timespec ts;
	int spins;
	ee = -1;
	for (spins = 0; spins < 50 && ee < 0; spins++)
	{
		ee = find_ee(pid);
		if (ee < 0)
		{
			ts.tv_sec = 0;
			ts.tv_nsec = 20000000L;
			nanosleep(&ts, NULL);
		}
	}
	if (ee < 0)
	{
		fprintf(stderr, "wedge: no EE thread in %d\n", pid);
		return 0;
	}
	if (ptrace(PTRACE_SEIZE, ee, NULL, NULL) != 0)
	{
		fprintf(stderr, "wedge: seize %d: %s\n", ee, strerror(errno));
		return 0;
	}
	if (ptrace(PTRACE_INTERRUPT, ee, NULL, NULL) != 0)
	{
		fprintf(stderr, "wedge: interrupt %d: %s\n", ee, strerror(errno));
		ptrace(PTRACE_DETACH, ee, NULL, NULL);
		return 0;
	}
	if (!wait_stopped(pid, ee))
	{
		fprintf(stderr, "wedge: EE %d did not stop\n", ee);
		ptrace(PTRACE_DETACH, ee, NULL, NULL);
		return 0;
	}
	ts.tv_sec = 1;
	ts.tv_nsec = 500000000L;
	nanosleep(&ts, NULL);
	if (ptrace(PTRACE_DETACH, ee, NULL, NULL) != 0)
		fprintf(stderr, "wedge: detach %d: %s\n", ee, strerror(errno));
	return 1;
}

/* 1 if this process may trace a child, 0 if the kernel refuses, -1 if the
 * probe itself failed. A refusal is EPERM, EACCES or ENOSYS from PTRACE_SEIZE. */
static int ptrace_permitted(void)
{
	pid_t child;
	int st;
	int err;
	child = fork();
	if (child < 0)
	{
		fprintf(stderr, "wedge: fork: %s\n", strerror(errno));
		return -1;
	}
	if (child == 0)
	{
		alarm(5);
		for (;;)
			pause();
	}
	if (ptrace(PTRACE_SEIZE, child, NULL, NULL) != 0)
	{
		err = errno;
		kill(child, SIGKILL);
		waitpid(child, &st, 0);
		if (err == EPERM || err == EACCES || err == ENOSYS)
			return 0;
		fprintf(stderr, "wedge: ptrace probe: %s\n", strerror(err));
		return -1;
	}
	ptrace(PTRACE_DETACH, child, NULL, NULL);
	kill(child, SIGKILL);
	waitpid(child, &st, 0);
	return 1;
}

static void rm_rf(const char* path)
{
	pid_t p;
	int st;
	p = fork();
	if (p < 0)
		return;
	if (p == 0)
	{
		execl("/bin/rm", "rm", "-rf", path, (char*)NULL);
		_exit(1);
	}
	waitpid(p, &st, 0);
}

static int run_case(const char* swdraw, const char* core, const char* casename,
		const char* scratch, const char* mark, char* line, size_t n, int hold)
{
	pid_t pid;
	int outfd;
	int errfd;
	int st;
	char outpath[256];
	char errpath[256];
	char buf[512];
	FILE* f;
	struct timespec ts;
	int spins;
	sprintf(outpath, "%s/out", scratch);
	sprintf(errpath, "%s/err", scratch);
	pid = fork();
	if (pid < 0)
		return 0;
	if (pid == 0)
	{
		outfd = open(outpath, O_CREAT | O_TRUNC | O_WRONLY, 0644);
		errfd = open(errpath, O_CREAT | O_TRUNC | O_WRONLY, 0644);
		if (outfd >= 0)
			dup2(outfd, 1);
		if (errfd >= 0)
			dup2(errfd, 2);
		if (mark)
			setenv("SWDRAW_MARK", mark, 1);
		execl(swdraw, swdraw, core, scratch, casename, (char*)NULL);
		perror("wedge: exec");
		_exit(127);
	}
	if (hold)
	{
		for (spins = 0; spins < 3000; spins++)
		{
			if (access(mark, R_OK) == 0)
				break;
			if (waitpid(pid, &st, WNOHANG) == pid)
			{
				fprintf(stderr, "wedge: case exited before the frame loop\n");
				return 0;
			}
			ts.tv_sec = 0;
			ts.tv_nsec = 10000000L;
			nanosleep(&ts, NULL);
		}
		if (access(mark, R_OK) != 0)
		{
			fprintf(stderr, "wedge: frame loop did not start\n");
			kill(pid, SIGKILL);
			waitpid(pid, &st, 0);
			return 0;
		}
		if (!hold_ee(pid))
		{
			kill(pid, SIGKILL);
			waitpid(pid, &st, 0);
			return 0;
		}
	}
	if (waitpid(pid, &st, 0) < 0)
		return 0;
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
	{
		fprintf(stderr, "wedge: case exit %d\n",
			WIFEXITED(st) ? WEXITSTATUS(st) : -1);
		f = fopen(errpath, "r");
		if (f)
		{
			while (fgets(buf, sizeof buf, f))
				fputs(buf, stderr);
			fclose(f);
		}
		return 0;
	}
	f = fopen(outpath, "r");
	if (!f)
		return 0;
	line[0] = 0;
	while (fgets(buf, sizeof buf, f))
	{
		if (strncmp(buf, "swdraw: ", 8) == 0)
		{
			strncpy(line, buf, n - 1);
			line[n - 1] = 0;
		}
	}
	fclose(f);
	return line[0] != 0;
}

/* One sample on stdin: the main tid, then "tid kind op timeout" rows.
 * Prints the tid pick_hold would hold, or -1. */
static int pick_from_stdin(void)
{
	int main_tid;
	int tid[32];
	int kind[32];
	unsigned long op[32];
	unsigned long timeout[32];
	int n;
	if (scanf("%d", &main_tid) != 1)
		return 2;
	n = 0;
	while (n < 32 &&
		scanf("%d %d %lu %lu", &tid[n], &kind[n], &op[n], &timeout[n]) == 4)
		n++;
	printf("%d\n", pick_hold(main_tid, tid, kind, op, timeout, n));
	return 0;
}

/* A child that is not stopped. wait_stopped has to return, not block. */
static int nostop(void)
{
	pid_t child;
	int st;
	child = fork();
	if (child < 0)
	{
		fprintf(stderr, "wedge: fork: %s\n", strerror(errno));
		return 1;
	}
	if (child == 0)
	{
		alarm(30);
		for (;;)
			pause();
	}
	if (wait_stopped(child, child))
	{
		fprintf(stderr, "wedge: treated a live thread as stopped\n");
		kill(child, SIGKILL);
		waitpid(child, &st, 0);
		return 1;
	}
	printf("wedge: gave up without a stop\n");
	kill(child, SIGKILL);
	waitpid(child, &st, 0);
	return 0;
}

int main(int argc, char** argv)
{
	char plain[512];
	char held[512];
	char scratch[64];
	char scratch2[64];
	char mark[80];
	int rc;
	int perm;
	if (argc == 2 && strcmp(argv[1], "--pick") == 0)
		return pick_from_stdin();
	if (argc == 2 && strcmp(argv[1], "--nostop") == 0)
		return nostop();
	if (argc != 4)
	{
		fprintf(stderr, "usage: wedge <swdraw> <core> <case>\n");
		return 2;
	}
	/* Where the kernel refuses ptrace the check cannot hold the EE.
	 * Skip; do not fail the suite and do not wait. */
	perm = ptrace_permitted();
	if (perm == 0)
	{
		printf("skip: wedge: ptrace is not permitted\n");
		fflush(stdout);
		return 0;
	}
	if (perm < 0)
		return 1;
	/* A missed stop or a detach that never returns must not hang the suite. */
	alarm(45);
	strcpy(scratch, "/tmp/swdraw-wedge-a.XXXXXX");
	strcpy(scratch2, "/tmp/swdraw-wedge-b.XXXXXX");
	if (!mkdtemp(scratch) || !mkdtemp(scratch2))
	{
		fprintf(stderr, "wedge: mkdtemp: %s\n", strerror(errno));
		return 1;
	}
	sprintf(mark, "%s/mark", scratch2);
	rc = 0;
	if (!run_case(argv[1], argv[2], argv[3], scratch, NULL, plain, sizeof plain, 0))
	{
		fprintf(stderr, "wedge: plain run failed\n");
		rc = 1;
	}
	else if (!run_case(argv[1], argv[2], argv[3], scratch2, mark, held, sizeof held, 1))
	{
		fprintf(stderr, "wedge: held run failed\n");
		rc = 1;
	}
	else
	{
		printf("plain %s", plain);
		printf("held  %s", held);
		if (strcmp(plain, held) != 0)
		{
			fprintf(stderr, "wedge: a late vsync changed the picture\n");
			rc = 1;
		}
	}
	rm_rf(scratch);
	rm_rf(scratch2);
	return rc;
}
