# Panduan GenieWin

GenieWin menambahkan animasi "genie" di Windows 11. Saat kamu minimize sebuah window, window itu
mengalir masuk ke ikonnya di taskbar. Saat dibuka lagi atau saat aplikasi dibuka, window itu
mengalir keluar. [English](GUIDE.md)

## 1. Download

1. Unduh file setup:
   - **Kebanyakan PC/laptop (Intel / AMD):**
     [GenieWin-Setup-x64.exe](https://github.com/Shall-bot/GenieWin/releases/latest/download/GenieWin-Setup-x64.exe)
   - **PC/laptop ARM (misalnya Snapdragon):**
     [GenieWin-Setup-arm64.exe](https://github.com/Shall-bot/GenieWin/releases/latest/download/GenieWin-Setup-arm64.exe)
     (belum dites)
2. Bingung pilih yang mana? Buka **Settings › System › About**, lalu lihat **System type**.
   "x64-based processor" berarti x64, dan "ARM-based processor" berarti arm64.
3. Browser mungkin bertanya apakah file mau disimpan, karena file ini belum banyak diunduh orang.
   Pilih **Keep**. Di Edge: **⋯ › Keep › Show more › Keep anyway**.

## 2. Install

1. Buka file yang sudah diunduh, `GenieWin-Setup-x64.exe`.
2. Windows mungkin menampilkan **"Windows protected your PC"**. Ini muncul karena file-nya belum
   ditandatangani digital (code signing berbayar), bukan karena file-nya berbahaya. Klik
   **More info**, lalu **Run anyway**.
3. Akan muncul jendela kecil. Klik **Install**.
   - Tidak perlu hak admin. GenieWin hanya terpasang untuk akunmu, di
     `%LOCALAPPDATA%\Programs\GenieWin`.
   - GenieWin otomatis masuk ke Start menu dan ke *Start with Windows*.
4. GenieWin langsung berjalan. Ikonnya berupa **corong biru muda** di pojok taskbar, dekat jam.
   Kalau tidak terlihat, klik tanda panah **^**. Ikonnya bisa kamu seret ke taskbar supaya
   selalu terlihat.

## 3. Pertama kali: matikan animasi bawaan Windows

Windows punya animasi minimize sendiri. Kalau tetap menyala, kamu akan melihat dua animasi
sekaligus. GenieWin akan bertanya satu kali:

- Klik **Turn it off for me**. Ini hanya mengubah efek itu saja, dan akan dinyalakan kembali
  kalau GenieWin di-uninstall.
- Atau lakukan sendiri: tekan **Win + R**, ketik `SystemPropertiesPerformance`, tekan Enter, lalu
  di tab **Visual Effects** hapus centang **"Animate windows when minimizing and maximizing"**.

Jangan pakai *Settings › Accessibility › Visual effects › Animation effects* untuk ini. Tombol
itu artinya "kurangi gerakan", dan GenieWin menghormatinya dengan tidak menganimasikan apa pun.

## 4. Cara pakai

Tidak ada yang perlu dipelajari. Minimize, buka lagi, dan buka aplikasi seperti biasa.

- **Minimize** (tombol **–**, klik di taskbar, atau Win + ↓): window mengalir masuk ke ikonnya
  di taskbar.
- **Buka lagi** (klik ikonnya di taskbar atau Alt + Tab): window mengalir keluar.
- **Buka aplikasi:** jendelanya mengalir keluar dari ikonnya di taskbar.

Ikon di tray:

| Aksi | Fungsi |
|---|---|
| **Klik kiri** | Menyalakan atau mematikan genie |
| **Klik kanan** | Menu: *Genie animations*, *Start with Windows*, *Quit*, dan *Turn off Windows' own minimize animation* selama animasi itu masih menyala |

## 5. Update

Unduh file setup terbaru, lalu jalankan. Akan muncul tombol **Update**. Klik, dan GenieWin
menutup versi yang sedang jalan lalu memasang versi baru. Cara ini juga untuk update dari v0.1
ke v1.0; v1.0 mulai dengan genie menyala, apa pun pengaturan di v0.1.

## 6. Uninstall

**Settings › Apps › Installed apps › GenieWin › ⋯ › Uninstall**, lalu konfirmasi. Ini menghapus
aplikasi, pengaturan, entri startup, dan entri Start menu. Animasi minimize bawaan Windows juga
dinyalakan lagi kalau dulu dimatikan oleh GenieWin.

## Kalau ada masalah

| Masalah | Solusi |
|---|---|
| Genie tidak muncul sama sekali | Pastikan ikon di tray ada dan *Genie animations* tercentang. Pastikan juga *Settings › Accessibility › Visual effects › Animation effects* **menyala**. |
| Muncul dua animasi | Matikan animasi bawaan Windows (langkah 3). |
| Antivirus memblokir atau menghapusnya | GenieWin memakai hook standar Windows yang kadang dicurigai antivirus. Izinkan GenieWin di antivirus, atau uninstall kalau kamu tidak nyaman. |
| Aplikasi atau game tertentu tidak beranimasi | Game dan aplikasi admin memang sengaja dilewati (lihat di bawah). Aplikasi 32-bit belum didukung. |
| Genie mengarah ke tengah taskbar | Ikon aplikasi itu di taskbar tidak dikenali. Laporkan nama aplikasinya di [Issues](https://github.com/Shall-bot/GenieWin/issues). |
| Tidak jalan otomatis saat Windows menyala | Klik kanan ikon tray, pastikan *Start with Windows* tercentang, dan GenieWin aktif di *Task Manager › Startup apps*. |

## Keamanan

- GenieWin memasang komponen kecil (`GenieHook.dll`) ke aplikasi lain lewat hook standar
  Windows, supaya bisa bertindak sebelum window di-minimize atau ditampilkan.
- **Game dikecualikan.** Komponen itu tidak pernah masuk ke game atau software anti-cheat
  (game Steam, Epic, Riot, EA, Ubisoft, Battle.net, Rockstar, GOG, dan Xbox, juga Valorant,
  Fortnite, Roblox, dan lainnya). Supaya benar-benar aman, tutup GenieWin sebelum main game online
  yang memakai anti-cheat tingkat kernel.
- **Aplikasi admin tidak disentuh.**
- **Tidak ada data yang keluar dari PC-mu.** GenieWin tidak punya kode jaringan, dan gambar window
  untuk animasi hanya disimpan di memori.

## Lapor masalah

Buka [Issue](https://github.com/Shall-bot/GenieWin/issues) baru dan sertakan:
- versi Windows (*Settings › System › About*),
- PC/laptop atau prosesor dan GPU-nya,
- apa yang terjadi, dan di aplikasi apa.

Log di `%LOCALAPPDATA%\GenieWin\genie.log` juga sangat membantu.
