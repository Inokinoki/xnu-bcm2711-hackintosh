/*
 * setsid: run a program in a session of its own (docs/x11-gnustep-plan.md, phase 2).
 *
 *   setsid PROGRAM [ARGUMENT...]
 *
 * For X programs started in the background by /etc/rc: in rc's process group they get its SIGHUP when rc, the
 * console's session leader, exits (Window Maker takes SIGHUP as "exit"). A process group leader cannot call
 * setsid(), so then the program runs in a child and this process exits.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: setsid program [argument ...]\n");
		return 2;
	}
	if (getpgrp() == getpid()) {
		pid_t pid = fork();
		if (pid < 0) {
			fprintf(stderr, "setsid: fork: %s\n", strerror(errno));
			return 1;
		}
		if (pid > 0)
			return 0;
	}
	if (setsid() < 0) {
		fprintf(stderr, "setsid: %s\n", strerror(errno));
		return 1;
	}
	execvp(argv[1], argv + 1);
	fprintf(stderr, "setsid: %s: %s\n", argv[1], strerror(errno));
	return 127;
}
