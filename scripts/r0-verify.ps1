param(
    [string]$ClassesDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\springboot\classes'),
    [string]$OutDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\tmp\r0-verify'),
    [string]$Report = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\reports\r0-verify.txt'),
    [string]$JavaHome = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path -LiteralPath $ClassesDir)) { throw "missing classes dir: $ClassesDir" }
$java = if ($JavaHome) { Join-Path $JavaHome 'bin\java.exe' } else { 'java' }
$javac = if ($JavaHome) { Join-Path $JavaHome 'bin\javac.exe' } else { 'javac' }
New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
New-Item -ItemType Directory -Path (Split-Path -Parent $Report) -Force | Out-Null

$listPath = Join-Path $OutDir 'classes.txt'
$classFiles = Get-ChildItem -LiteralPath $ClassesDir -Recurse -Filter '*.class' -File | Sort-Object FullName
$base = (Resolve-Path -LiteralPath $ClassesDir).Path.TrimEnd('\') + '\'
$names = New-Object System.Collections.Generic.List[string]
foreach ($f in $classFiles) {
    $rel = $f.FullName.Substring($base.Length) -replace '\\','/'
    if ($rel -eq 'module-info.class' -or $rel.EndsWith('/module-info.class')) { continue }
    $names.Add(($rel.Substring(0, $rel.Length - 6) -replace '/','.'))
}
[IO.File]::WriteAllLines($listPath, $names, (New-Object System.Text.UTF8Encoding($false)))

$src = Join-Path $OutDir 'R0VerifyAll.java'
$code = @'
import java.io.*;
import java.lang.reflect.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;

public class R0VerifyAll {
    public static void main(String[] args) throws Exception {
        if (args.length < 2) {
            System.err.println("usage: R0VerifyAll <class-list> <report> [reflect]");
            System.exit(2);
        }
        List<String> names = Files.readAllLines(Paths.get(args[0]), StandardCharsets.UTF_8);
        boolean reflect = args.length > 2 && "reflect".equals(args[2]);
        ClassLoader cl = ClassLoader.getSystemClassLoader();
        List<String> failures = new ArrayList<>();
        int pass = 0;
        for (String raw : names) {
            String name = raw.trim();
            if (name.isEmpty() || name.startsWith("#")) continue;
            try {
                Class<?> c = Class.forName(name, false, cl);
                if (reflect) {
                    c.getDeclaredFields();
                    c.getDeclaredMethods();
                    c.getDeclaredConstructors();
                    c.getGenericSuperclass();
                    c.getDeclaredAnnotations();
                }
                pass++;
            } catch (Throwable t) {
                Throwable cause = t;
                StringBuilder sb = new StringBuilder(name).append(": ");
                while (cause != null) {
                    sb.append(cause.getClass().getName()).append(": ").append(cause.getMessage());
                    if (cause.getCause() != null && cause.getCause() != cause) sb.append(" <- ");
                    cause = cause.getCause();
                }
                failures.add(sb.toString());
            }
        }
        StringBuilder out = new StringBuilder();
        out.append("R0 java -Xverify:all ").append(reflect ? "(load+reflect)" : "(load)").append('\n');
        out.append("total=").append(names.size()).append(" pass=").append(pass)
           .append(" fail=").append(failures.size()).append('\n');
        for (String f : failures) out.append(f).append('\n');
        Files.write(Paths.get(args[1]), out.toString().getBytes(StandardCharsets.UTF_8));
        System.out.print(out);
        System.exit(failures.isEmpty() ? 0 : 1);
    }
}
'@
[IO.File]::WriteAllText($src, $code, (New-Object System.Text.UTF8Encoding($false)))
$runnerDir = Join-Path $OutDir 'runner'
New-Item -ItemType Directory -Path $runnerDir -Force | Out-Null
& $javac -encoding UTF-8 -d $runnerDir $src
if ($LASTEXITCODE -ne 0) { throw "javac failed for R0VerifyAll" }

$cpParts = New-Object System.Collections.Generic.List[string]
$cpParts.Add((Resolve-Path -LiteralPath $ClassesDir).Path)
$cpParts.Add($runnerDir)
foreach ($dir in @((Join-Path $root 'build\springboot\jars'), (Join-Path $root 'build\deps\jars'))) {
    if (Test-Path -LiteralPath $dir) {
        Get-ChildItem -LiteralPath $dir -Filter '*.jar' -File | Sort-Object FullName | ForEach-Object { $cpParts.Add($_.FullName) }
    }
}
$cp = $cpParts -join ';'
& $java -Xverify:all -cp $cp R0VerifyAll $listPath $Report reflect
$rc = $LASTEXITCODE
Write-Output ("R0 report: " + $Report + " (exit=" + $rc + ")")
exit $rc