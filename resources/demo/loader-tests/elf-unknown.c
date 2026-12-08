/* STEP9 negative test: imports a function no table has. */
extern int bobo_no_such_function(int);
__attribute__((visibility("default"))) int app_main(int argc, char *argv[]) {
  (void)argv;
  return bobo_no_such_function(argc);
}
