/*
 * Phase 0 of docs/x11-gnustep-plan.md: does the GNUstep Objective-C runtime (libobjc2) work on this kernel and
 * userland? Built with -fobjc-runtime=gnustep-1.9 (classes register from constructors) and our own root class,
 * since NSObject comes from gnustep-base. Each check prints "objctest: <name> ok"; the last line is
 * OBJCTEST-PASS when all of them passed.
 *
 * Covers: message sends, class methods, super, categories, protocols, classes built at run time,
 * imp_implementationWithBlock (trampolines in memory made executable at run time), associated objects,
 * @try/@catch/@finally (unwinder, personality, thread-local data), @synchronized, weak references,
 * and messages from four threads at once (SMP).
 */
#include <objc/runtime.h>
#include <objc/message.h>
#include <objc/objc-arc.h>
#include <objc/objc-exception.h>
#include <objc/hooks.h>
#include <Block.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unwind.h>

#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

static int failures;

static void
where(const char *what, uintptr_t addr)
{
	Dl_info info;
	if (dladdr((void *)addr, &info)) {
		printf("objctest:   %s %#lx = %s+%#lx (%s, base %p)\n", what, (unsigned long)addr,
		    info.dli_sname ? info.dli_sname : "?",
		    (unsigned long)(addr - (uintptr_t)(info.dli_saddr ? info.dli_saddr : info.dli_fbase)),
		    info.dli_fname, info.dli_fbase);
	} else {
		printf("objctest:   %s %#lx (no image)\n", what, (unsigned long)addr);
	}
}

/* a crash prints where it happened, then the process exits */
static void
crashed(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = ctx;
	printf("objctest: CRASH signal %d at address %p\n", sig, si->si_addr);
	where("pc", (uintptr_t)uc->uc_mcontext->__ss.__pc);
	where("lr", (uintptr_t)uc->uc_mcontext->__ss.__lr);
	uintptr_t *fp = (uintptr_t *)uc->uc_mcontext->__ss.__fp;
	for (int i = 0; i < 6 && fp != NULL && ((uintptr_t)fp & 7) == 0; i++) {
		where("ret", fp[1]);
		fp = (uintptr_t *)fp[0];
	}
	fflush(stdout);
	_exit(128 + sig);
}

static void
running(const char *name)
{
	printf("objctest: running %s\n", name);
	fflush(stdout);
}

static void
check(const char *name, int ok)
{
	printf("objctest: %s %s\n", name, ok ? "ok" : "FAILED");
	fflush(stdout);
	if (!ok) {
		failures++;
	}
}

@protocol Answering
- (int)answer;
@end

__attribute__((objc_root_class))
@interface Root {
	Class isa;
	int refs;
}
+ (id)alloc;
+ (id)new;
+ (Class)class;
- (id)init;
- (id)retain;
- (void)release;
- (id)autorelease;
- (void)dealloc;
- (Class)class;
@end

@implementation Root
+ (id)alloc { return class_createInstance(self, 0); }
+ (id)new { return [[self alloc] init]; }
+ (Class)class { return self; }
- (id)init { refs = 1; return self; }
- (id)retain { __atomic_add_fetch(&refs, 1, __ATOMIC_RELAXED); return self; }
- (void)release { if (__atomic_sub_fetch(&refs, 1, __ATOMIC_ACQ_REL) == 0) { [self dealloc]; } }
- (id)autorelease { return self; }
- (void)dealloc { objc_delete_weak_refs(self); object_dispose(self); }
- (Class)class { return object_getClass(self); }
@end

@interface Counter : Root <Answering> {
@public
	long count;
}
- (int)answer;
- (void)bump;
+ (int)classAnswer;
@end

@implementation Counter
- (int)answer { return 40; }
- (void)bump { count++; }
+ (int)classAnswer { return 7; }
@end

@interface Sub : Counter
@end

@implementation Sub
- (int)answer { return [super answer] + 2; }
@end

@interface Counter (Extra)
- (int)extra;
@end

@implementation Counter (Extra)
- (int)extra { return 99; }
@end

@interface Boom : Root {
@public
	int code;
}
@end

@implementation Boom
@end

static int
runtime_answer(id self, SEL _cmd)
{
	return 5;
}

/* the unwinder must find unwind info for objctest's frames; the walk ends at main (dyld's start has none) */
static int frames;
static _Unwind_Reason_Code backtrace_result;

static _Unwind_Reason_Code
count_frame(struct _Unwind_Context *ctx, void *arg)
{
	uintptr_t ip = _Unwind_GetIP(ctx);
	Dl_info info;
	if (frames < 8) {
		printf("objctest:   frame %d ip %#lx %s\n", frames, (unsigned long)ip,
		    dladdr((void *)ip, &info) && info.dli_sname ? info.dli_sname : "?");
	}
	frames++;
	return _URC_NO_REASON;
}

static void __attribute__((noinline))
backtrace_here(void)
{
	frames = 0;
	backtrace_result = _Unwind_Backtrace(count_frame, NULL);
	printf("objctest:   _Unwind_Backtrace -> %d after %d frames\n", backtrace_result, frames);
}

static void
uncaught(id exception)
{
	printf("objctest: exceptions FAILED: no handler found for %p (class %s)\n", exception,
	    class_getName(object_getClass(exception)));
	printf("objctest: %d checks failed before this\n", failures);
	fflush(stdout);
	exit(3);
}

/*
 * Weak loads of objects whose class has its own retain/release (not the runtime's fast ARC path) go through this
 * hook; gnustep-base's NSObject sets it, our test root class has to. Under the weak-reference lock the object is
 * alive, so hand it back for the runtime to retain.
 */
static id
weak_load(id obj)
{
	return obj;
}

static void *
thread_main(void *arg)
{
	Counter *c = arg;
	for (int i = 0; i < 100000; i++) {
		@synchronized(c) {
			[c bump];
		}
	}
	return NULL;
}

int
main(void)
{
	printf("objctest: start\n");
	static char altstack[64 * 1024];
	stack_t ss = { .ss_sp = altstack, .ss_size = sizeof(altstack) };
	sigaltstack(&ss, NULL);
	struct sigaction sa = { .sa_sigaction = crashed, .sa_flags = SA_SIGINFO | SA_ONSTACK };
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);

	Counter *c = [Counter new];
	check("message send", [c answer] == 40);
	check("class method", [Counter classAnswer] == 7);
	Sub *s = [Sub new];
	check("super", [s answer] == 42);
	check("category", [s extra] == 99);
	check("isKindOf by hand", class_getSuperclass([Sub class]) == [Counter class]);
	check("protocol", class_conformsToProtocol([Counter class], @protocol(Answering)) &&
	    class_conformsToProtocol([Sub class], @protocol(Answering)));
	check("respondsTo", class_respondsToSelector([Sub class], @selector(extra)) &&
	    !class_respondsToSelector([Sub class], @selector(nonexistent)));

	/* a class made at run time */
	Class made = objc_allocateClassPair([Root class], "MadeAtRunTime", 0);
	class_addMethod(made, sel_registerName("answer"), (IMP)runtime_answer, "i@:");
	objc_registerClassPair(made);
	id m = [[made alloc] init];
	check("runtime class", objc_getClass("MadeAtRunTime") == made &&
	    ((int (*)(id, SEL))objc_msgSend)(m, sel_registerName("answer")) == 5);

	/* a method whose IMP is a block: libobjc2 writes trampolines and maps them executable */
	int base = 30;
	IMP bimp = imp_implementationWithBlock(^int (id self) { return base + 3; });
	class_addMethod(made, sel_registerName("blockAnswer"), bimp, "i@:");
	check("block IMP", bimp != NULL &&
	    ((int (*)(id, SEL))objc_msgSend)(m, sel_registerName("blockAnswer")) == 33);

	/* blocks are objects of the runtime's block classes */
	int (^blk)(int) = ^int (int x) { return x + base; };
	int (^heap)(int) = Block_copy(blk);
	check("block copy", heap(12) == 42 && object_getClass((id)heap) != Nil);
	Block_release(heap);

	/* associated objects */
	static char key;
	objc_setAssociatedObject(c, &key, s, OBJC_ASSOCIATION_ASSIGN);
	check("associated object", objc_getAssociatedObject(c, &key) == s);

	/* weak references are cleared when the object goes away */
	running("weak: store");
	_objc_weak_load = weak_load;
	id weak = nil;
	Counter *w = [Counter new];
	objc_storeWeak(&weak, w);
	running("weak: load");
	/* objc_loadWeak retains (our -retain) and autoreleases (our -autorelease does nothing): balance it */
	id loaded = objc_loadWeak(&weak);
	int before = loaded == w;
	[loaded release];
	running("weak: release");
	[w release];
	running("weak: load after release");
	check("weak reference", before && objc_loadWeak(&weak) == nil);

	/* four threads sending messages under @synchronized */
	running("threads");
	pthread_t t[4];
	c->count = 0;
	for (int i = 0; i < 4; i++) {
		pthread_create(&t[i], NULL, thread_main, c);
	}
	for (int i = 0; i < 4; i++) {
		pthread_join(t[i], NULL);
	}
	check("threads and @synchronized", c->count == 400000);

	/* exceptions last: a failure there aborts the process */
	running("backtrace");
	backtrace_here();
	check("unwinder walks the stack", frames >= 2 && backtrace_result == _URC_END_OF_STACK);
	objc_setUncaughtExceptionHandler(uncaught);
	int caught_any = 0;
	running("exceptions");
	@try {
		@throw [Boom new];
	} @catch (id e) {
		caught_any = 1;
	}
	check("exceptions (catch id)", caught_any);
	int finally_ran = 0, caught = 0;
	@try {
		@try {
			Boom *b = [Boom new];
			b->code = 17;
			@throw b;
		} @finally {
			finally_ran = 1;
		}
	} @catch (Counter *wrong) {
		caught = -1;
	} @catch (Boom *b) {
		caught = b->code;
	}
	check("exceptions (catch by class, finally)", caught == 17 && finally_ran);

	if (failures == 0) {
		printf("objctest: OBJCTEST-PASS\n");
	} else {
		printf("objctest: %d checks failed\n", failures);
	}
	return failures != 0;
}
