/* STEP9 negative test: imports rt_kprintf (RTM-exported by the SiFli SDK, not BoBo host API). */
extern void rt_kprintf(const char *fmt, ...);
__attribute__((visibility("default"))) int app_main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;
  rt_kprintf("elf-badimport: this must never run\n");
  return 1;
}
