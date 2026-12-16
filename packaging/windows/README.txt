T-Code for Windows
==================

T-Code is a code editor and IDE: an editor with language servers (clangd and others), git,
search, a terminal, build, run, test and a debugger. This is its Windows build (Windows 10 and
11, x86_64). It comes as an installer (t-code-<version>-windows-x86_64-setup.exe) and as a
zip whose folder runs where it is put (bin\t-code.exe).


"Windows protected your PC" / "Unknown publisher"
-------------------------------------------------

T-Code is not signed with a code signing certificate (they are paid for each year, and T-Code
is a free project). Windows SmartScreen therefore does not know who made it, and when you
start the installer or t-code.exe from a download it may show:

    Windows protected your PC
    Microsoft Defender SmartScreen prevented an unrecognized app from starting.

This says only that the file is unsigned and not yet common, not that something was found in
it. To start it anyway:

  1. Click "More info".
  2. Check that the app is t-code-...-setup.exe (or t-code.exe) and the publisher is
     "Unknown publisher".
  3. Click "Run anyway".

The installer's own User Account Control window, shown only when installing for all users,
also says "Unknown publisher"; answer Yes.

For the zip: before unpacking it, right-click it, choose Properties, tick "Unblock" and click
OK. Windows then does not ask again for each program in the folder.

Do this only for a file you downloaded from T-Code's GitHub releases page (link below). To
check that the file is the one released, compare its SHA-256 checksum with the one in
SHA256SUMS.txt on the same release page. In PowerShell:

    Get-FileHash .\t-code-<version>-windows-x86_64-setup.exe

The Hash printed must equal the line for that file in SHA256SUMS.txt. If it does not, do not
run the file. Since T-Code is open source, you can also read and build it yourself (below).


First start
-----------

The first start after installing or unpacking takes about 15 seconds: Windows Defender scans
each of the program's libraries the first time they are loaded. Later starts take a second or
two.


What else to install
--------------------

T-Code does not bring these with it; it finds them on PATH, in MSYS2 (C:\msys64) or in Git
for Windows when they are installed where their installers put them:

  - Git:                 https://git-scm.com/download/win  (or: winget install Git.Git)
  - C and C++:           MSYS2 (https://www.msys2.org/), then in its UCRT64 shell:
                         pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-clang-tools-extra
                                   mingw-w64-ucrt-x86_64-gdb make
  - Python plugins:      Python 3 (https://www.python.org/ or: winget install Python.Python.3.13)

Other languages need their language servers (pyright, rust-analyzer, gopls, ...) on PATH.


Using it
--------

  - From the Start menu: T-Code.
  - On a folder in Explorer: right-click, "Open with T-Code" (if picked when installing).
  - From a terminal: t-code <folder or file> (if "Add t-code to PATH" was picked).

Settings live in %LOCALAPPDATA%\t-code, the log in %LOCALAPPDATA%\t-code\t-code.log.


Uninstalling, and every place T-Code puts files
-----------------------------------------------

Uninstall it from Settings > Apps > Installed apps > T-Code > Uninstall (or Control Panel >
Programs and Features). The uninstaller removes everything the installer made, and then asks
whether to delete your settings and cache too; answer Yes to leave nothing behind. For the
zip, delete its folder and the "Your data" places below.

To check by hand, or to clean up after a zip, these are all the places:

What the installer makes (the uninstaller removes all of it):

  - The program:   %LOCALAPPDATA%\Programs\T-Code          (installed for you)
                   C:\Program Files\T-Code                  (installed for all users)
                   or the folder picked while installing
  - Start menu:    %APPDATA%\Microsoft\Windows\Start Menu\Programs\T-Code.lnk
                   (all users: %PROGRAMDATA%\Microsoft\Windows\Start Menu\Programs\T-Code.lnk)
  - Desktop:       T-Code.lnk on the desktop, if picked
  - PATH:          the program's bin folder in your PATH (all users: the system's PATH),
                   if picked
  - Registry, under HKEY_CURRENT_USER (all users: HKEY_LOCAL_MACHINE):
      Software\Classes\Applications\t-code.exe                  "Open with"
      Software\Classes\Directory\shell\t-code                   "Open with T-Code" on folders
      Software\Classes\Directory\Background\shell\t-code        ... and inside a folder
      Software\Microsoft\Windows\CurrentVersion\App Paths\t-code.exe
      Software\Microsoft\Windows\CurrentVersion\Uninstall\{0A353DD4-40CB-4882-8D9A-76E9E3ACE853}_is1

Your data, which T-Code makes while it runs (removed when you answer Yes to the uninstaller's
question; the zip makes the same):

  - %LOCALAPPDATA%\t-code              settings, sessions, log, plugins you installed
  - %LOCALAPPDATA%\cache\t-code        cache: crash recovery, previews, plugin downloads
  - %LOCALAPPDATA%\cache\t-code-*      plugins built on your machine (format-on-save, spell, ...)
  - %LOCALAPPDATA%\cache\gtk-4.0       GTK's cache (the cache folder itself goes when empty)
  - %TEMP%\t-code-*                    sockets and scripts of a running T-Code

Not removed, since they are not T-Code's: programs you installed yourself (Git, MSYS2, Python,
language servers), and the .t-code folder or tasks file a project may have in its own folder.


License
-------

T-Code is under the MIT License (licenses\t-code-LICENSE.txt). The libraries in this build
(GTK, GLib and others, from MSYS2) keep their own licenses, which are in the licenses folder;
licenses\packages.txt lists each package and its version.


T-Code Windows için (Türkçe)
============================

T-Code bir kod editörü ve IDE'dir. Bu, Windows 10 ve 11 (x86_64) sürümüdür: bir kurulum
dosyası ve kurulum istemeden çalışan bir zip olarak gelir.

"Windows bilgisayarınızı korudu" / "Bilinmeyen yayımcı" uyarısı
----------------------------------------------------------------

T-Code bir kod imzalama sertifikasıyla imzalı değil (bu sertifikalar her yıl ücretli, T-Code
ise ücretsiz bir proje). Bu yüzden Windows SmartScreen kimin yaptığını bilmiyor ve indirilen
kurulum dosyasını ya da t-code.exe'yi açarken bu uyarıyı gösterebilir. Bu, dosyada bir şey
bulunduğu anlamına gelmez; yalnız imzasız ve henüz yaygın olmadığını söyler. Yine de açmak için:

  1. "Ek bilgi"ye tıklayın.
  2. Uygulamanın t-code-...-setup.exe (ya da t-code.exe), yayımcının "Bilinmeyen yayımcı"
     olduğunu görün.
  3. "Yine de çalıştır"a tıklayın.

Yalnız herkes için kurulumda çıkan Kullanıcı Hesabı Denetimi penceresi de "Bilinmeyen
yayımcı" der; Evet deyin.

Zip için: açmadan önce zip'e sağ tıklayın, Özellikler'de "Engellemeyi kaldır"ı işaretleyip
Tamam deyin. Windows klasördeki programların her biri için ayrıca sormaz.

Bunu yalnız T-Code'un GitHub sürümler sayfasından (aşağıdaki bağlantı) indirdiğiniz dosya için
yapın. Dosyanın yayımlanan dosya olduğunu doğrulamak için SHA-256 özetini aynı sayfadaki
SHA256SUMS.txt ile karşılaştırın. PowerShell'de:

    Get-FileHash .\t-code-<sürüm>-windows-x86_64-setup.exe

Çıkan Hash, SHA256SUMS.txt'teki o dosyanın satırıyla aynı olmalı; değilse dosyayı
çalıştırmayın. T-Code açık kaynak olduğu için kodunu okuyup kendiniz de derleyebilirsiniz.

Kaldırma: Ayarlar > Uygulamalar > Yüklü uygulamalar > T-Code > Kaldır. Kaldırıcı kurulumun
yaptığı her şeyi siler, sonra ayarların ve önbelleğin de silinip silinmeyeceğini sorar; hiçbir
şey kalmasın istiyorsanız Evet deyin. T-Code'un dosya bıraktığı tüm yerler yukarıdaki
"Uninstalling, and every place T-Code puts files" bölümünde listeli; zip kullanıyorsanız
klasörü ve o bölümdeki "Your data" konumlarını silin.

İlk açılış yaklaşık 15 saniye sürer (Windows Defender kütüphaneleri ilk yüklenişte tarar);
sonrakiler bir iki saniye. Git, C/C++ araçları (MSYS2) ve Python ayrıca kurulmalıdır: yukarıdaki
"What else to install" bölümüne bakın.


Source code / Kaynak kodu
=========================

https://github.com/suacayipkisi/t-code

Releases / Sürümler: https://github.com/suacayipkisi/t-code/releases
