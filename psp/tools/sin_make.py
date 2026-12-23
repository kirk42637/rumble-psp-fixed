"""Compila los Makefile del port sin make ni sh, para que el armador de Windows solo necesite el compilador de PSP.

Entiende lo que usan esos Makefile: variables simples, CFLAGS por objeto y la regla de dibujo.o. Los pasos y las opciones
son los de build.mak y build_prx.mak del PSPSDK.
"""
import os
import re
import shlex
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def build(folder: Path, pspdev: Path, env: dict) -> tuple[int, str]:
    """Compila folder/Makefile. Devuelve (código, registro), como haría make."""
    text = re.sub(r"\\\n\s*", " ", (folder / "Makefile").read_text("utf-8"))
    var = {k: v.strip() for k, v in re.findall(r"^(\w+)\s*=[ \t]*(.*)$", text, re.M)}
    extra = {}
    for objs, flags in re.findall(r"^([\w. ]+): CFLAGS \+= (.*)$", text, re.M):
        for o in objs.split():
            extra.setdefault(o, []).extend(shlex.split(flags))
    kernel, log = var.get("USE_KERNEL_LIBS") == "1", []
    bindir, psp = pspdev / "bin", pspdev.as_posix() + "/psp"
    lib = f"{psp}/sdk/lib"
    exe = ".exe" if os.name == "nt" else ""

    def run(tool, *args):
        p = subprocess.run([str(bindir / (tool + exe)), *args], cwd=folder, env=env, capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
        log.append(" ".join([tool, *args]) + "\n" + p.stdout + p.stderr)
        if p.returncode:
            raise RuntimeError(f"{tool} failed with exit code {p.returncode}")

    def through_file(args):
        # Windows no acepta órdenes de más de 32 KB: los argumentos van en un archivo
        (folder / "enlace.rsp").write_text("\n".join('"' + a.replace("\\", "/") + '"' for a in args) + "\n", "utf-8")
        return "@enlace.rsp"

    cflags = ["-I.", f"-I{psp}/include", f"-I{psp}/sdk/include", *shlex.split(var.get("CFLAGS", "")),
              f"-D_PSP_FW_VERSION={var.get('PSP_FW_VERSION', '600')}"]

    def compile_one(o):
        src = next(folder / (o[:-2] + s) for s in (".c", ".S") if (folder / (o[:-2] + s)).exists())
        run("psp-gcc", *cflags, *extra.get(o, []), "-c", "-o", o, src.name)

    try:
        objs = shlex.split(var["OBJS"])
        rule = re.search(r"^dibujo\.o: ((?:\w+\.o )+)dibujo\.ld$", text, re.M)
        parts = rule.group(1).split() if rule else []
        mine = [o for o in objs if "/" not in o and o != "dibujo.o"] + parts
        with ThreadPoolExecutor(os.cpu_count() or 4) as ex:
            list(ex.map(compile_one, mine))
        if parts:
            run("psp-ld", "-r", "-T", "dibujo.ld", "-o", "dibujo.o", *parts)
        t = var["TARGET"]
        dirs = ["-L.", f"-L{psp}/lib", f"-L{lib}"]
        script = f"-Wl,-q,-T{lib}/linkfile.prx"
        user = shlex.split(var.get("LDFLAGS", ""))
        libs = shlex.split(var.get("LIBS", ""))
        if kernel:
            args = [*dirs, script, "-nostartfiles", "-Wl,-zmax-page-size=128", *user, *objs, "-nostdlib", *libs, "-lpspdebug",
                    "-lpspdisplay_driver", "-lpspctrl_driver", "-lpspmodinfo", "-lpspsdk", "-lpspkernel"]
        else:
            args = [*dirs, f"-specs={lib}/prxspecs", script, *user, "-Wl,-zmax-page-size=128", *objs, f"{lib}/prxexports.o",
                    *libs, "-lpspdebug", "-lpspdisplay", "-lpspge", "-lpspctrl", "-lpspnet", "-lpspnet_apctl"]
        run("psp-gcc", through_file([*cflags, *args, "-o", f"{t}.elf"]))
        run("psp-fixup-imports", f"{t}.elf")
        run("psp-prxgen", f"{t}.elf", f"{t}.prx")
        if "EBOOT.PBP" in var.get("EXTRA_TARGETS", ""):
            run("mksfoex", "-d", f"MEMSIZE={var.get('PSP_LARGE_MEMORY', '2')}", var.get("PSP_EBOOT_TITLE", t), "PARAM.SFO")
            pic = lambda k: var.get("PSP_EBOOT_" + k, "NULL")
            run("pack-pbp", "EBOOT.PBP", "PARAM.SFO", pic("ICON"), pic("ICON1"), pic("PIC0"), pic("PIC1"), pic("SND0"),
                f"{t}.prx", "NULL")
    except (RuntimeError, StopIteration, OSError) as e:
        return 1, "".join(log) + f"\n{e}\n"
    return 0, "".join(log)
