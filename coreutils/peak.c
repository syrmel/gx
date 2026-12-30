/* peak OUT PROG ARGV0 ARG...: run PROG, write its peak resident memory in KB to OUT.
 * The measurement can't come from Python: a child's peak includes what its
 * parent held before exec, so this small process forks it instead. */
#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct rusage ru;
	pid_t pid;
	int st;
	FILE *f;

	if (argc < 4)
		return 125;
	pid = fork();
	if (pid < 0)
		return 125;
	if (pid == 0) {
		execv(argv[2], argv + 3);
		_exit(127);
	}
	if (wait4(pid, &st, 0, &ru) < 0)
		return 125;
	if ((f = fopen(argv[1], "w")))
		fprintf(f, "%ld\n", ru.ru_maxrss), fclose(f);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
