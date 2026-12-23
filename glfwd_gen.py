import sys

skip = {"glBegin", "glEnd", "glClear", "glFlush", "glFinish"}
syms = [s for s in open(sys.argv[1]).read().split() if s not in skip]
asm = open(sys.argv[2], "w")
tab = open(sys.argv[3], "w")
asm.write('.section .note.GNU-stack,"",@progbits\n.data\n.balign 8\n')
for s in syms:
    asm.write(".global %s_ptr\n%s_ptr:\n\t.quad 0\n" % (s, s))
asm.write(".text\n")
for s in syms:
    asm.write(".global %s\n.type %s, @function\n%s:\n" % (s, s, s))
    asm.write("\tmovq %s_ptr@GOTPCREL(%%rip), %%rax\n\tjmp *(%%rax)\n" % s)
    asm.write(".size %s, .-%s\n" % (s, s))
tab.write("struct Slot { const char* name; void** ptr; };\n")
for s in syms:
    tab.write("extern void* %s_ptr;\n" % s)
tab.write("const struct Slot gGlSlots[] = {\n")
for s in syms:
    tab.write('\t{"%s", &%s_ptr},\n' % (s, s))
tab.write("};\nconst int gGlSlotCount = sizeof(gGlSlots)/sizeof(gGlSlots[0]);\n")
