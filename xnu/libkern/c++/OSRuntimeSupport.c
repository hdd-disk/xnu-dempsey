// These functions have been moved inline but we need to continue
// exporting the mangled functions for loadable drivers compiled on older
// systems.
// Note that I have had to manually mangle the symbols names.
#if __GNUC__ >= 3
    void _ZN11OSMetaClassdlEPvm(void *mem, unsigned long size);
    void _ZN11OSMetaClassdlEPvm(__attribute__((__unused__)) void *mem, __attribute__((__unused__)) unsigned long size) { }
#endif


/*
 * A current compiler registers the destructors of global objects with
 * __cxa_atexit. The kernel never runs those destructors, so the
 * registration is a no-op.
 */
int
__cxa_atexit(
	void	(*dtor)(void *),
	void	*obj,
	void	*dso_handle)
{
	(void)dtor;
	(void)obj;
	(void)dso_handle;
	return 0;
}
