/* elf_loader rounds .text size up to four bytes and uses the rounded
 * virtual range when mapping pointers. Keep the next section outside it.
 * This augments the toolchain's default shared-ELF script. */
SECTIONS
{
    .rodata ALIGN(4) : { *(.rodata .rodata.* .gnu.linkonce.r.*) }
}
INSERT AFTER .text;
/* operator new and delete and std::nothrow (src/rep4_new.cpp) stay local:
 * a relocation by symbol name would be refused as an import. */
VERSION
{
    { local: _Znw*; _Zna*; _Zdl*; _Zda*; _ZSt7nothrow; };
}
