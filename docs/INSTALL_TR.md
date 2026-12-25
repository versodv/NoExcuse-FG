# NoExcuse (`noexcuse-fg`) — RDNA 4, 3 ve 2 için FSR 4 ML Frame Generation (`Auto / 2×–6×`)

**NoExcuse**, **AMD RDNA 4 (`RX 9000`)**, **RDNA 3 / 3.5 (`RX 7000`, ROG Ally vb.)** ve **RDNA 2 (`RX 6000`)** ekran kartlarında OptiScaler gerekmeden **FSR 4.0.2 ML Frame Generation** ve **`Auto / 2×–6×` Multi-Frame Generation** çalıştırır.

> [!CAUTION]
> **Sadece Tek Oyunculu (Single-Player) Oyunlar İçindir:** EAC, BattlEye, Ricochet, Vanguard, VAC gibi Anti-Cheat korumalı çevrimiçi / çok oyunculu oyunlarda **kesinlikle kullanmayın**; hesabınız yasaklanabilir.

> [!IMPORTANT]
> **Sıfır AMD Dosyası:** İndirdiğiniz arşivde hiçbir AMD DLL'i veya tescilli shader bulunmaz. RDNA 4'te shader derlemesi bile gerekmez; RDNA 3 ve RDNA 2 için gereken yerel paketler kurulum sırasında kendi bilgisayarınızdaki resmi AMD FSR 4.0.2 DLL'inden tek seferlik otomatik oluşturulur.

---

## 1. Hızlı Kurulum (3 Adım — Derleyici Gerekmez)

1. [Releases](https://github.com/versodv/noexcuse-fg/releases/latest) sayfasından **`noexcuse-fg-v1.5.9.7-release.zip`** dosyasını indirin ve bir klasöre çıkarın (ör. `C:\NoExcuse\`).
2. **`install_game.bat`** dosyasına çift tıklayın (veya oyun klasörünü üzerine sürükleyin):
   - **İlk kurulum (bilgisayarda 1 kez, otomatik):** RDNA 4 kartlarda shader derlemesini atlar. `v1.5.6–v1.5.7.10` yerel shader paketleri doğrudan yeniden kullanılır (yeniden derleme gerekmez); `v1.5.5.x` ve öncesi tek seferlik ~20 sn yenileme yapar. Mevcut `rdna3_mlfg.ini` dosyanız `ConfigVersion=158` ile güncellenir ve yeni varsayılan **`Vice Sunset`** teması aktif olur (elle seçtiğiniz diğer temalar korunur).
   - **Oyun kurulumu:** Otomatik bulunan listeden oyununuzu seçin (Steam, Epic, GOG, Xbox veya herhangi bir klasör). Orijinal dosyalar yedeklenir; istediğiniz zaman **`uninstall_game.bat`** ile tek tıkla kaldırabilirsiniz.
   - **Adrenalin FSR 4 Upscaler Korunur (SteamStub Dahil):** Tek DLL'li FSR 3.1 oyunlarında (Spider-Man vb.) güçlendirilmiş Zero-Touch modu orijinal AMD imzalı `amd_fidelityfx_dx12.dll` dosyasına dokunmaz; AMD Adrenalin'in doğal FSR 4 Upscaler yükseltmesi bozulmadan çalışmaya devam eder.
   - **İsteğe Bağlı OptiScaler v10+ Desteği:** Bağımsız (standalone) kurulumda OptiScaler gerekmez; ancak OptiScaler v10+ ile kullanmak isterseniz DLL'i `OptiScaler\custom\NoExcuse-FG\ffx_fg\` (ve/veya `dlssg\nvngx_dlssg.dll`) klasörüne koyduğunuzda `[Insert]` → `PLUGINS → NoExcuse-FG` sekmesi otomatik açılır ve yerleşik `[Home]` menüsü çakışmaması için otomatik gizlenir.
3. Oyunu açın, grafik ayarlarından **FSR 3.1 Frame Generation**'ı seçin ve oyun içinde **`Home`** tuşuna basın!
   > **Önemli (*Cyberpunk 2077* vb.):** Oyun içinde hem **FSR 3.1 FG** hem **FSR 4 FG** seçeneği varsa **FSR 3.1 FG** seçin — NoExcuse-FG (`v1.5.9.7+`, `UpgradeFsr31=1`) arka planda otomatik olarak **FSR 4.0.2 MLFG + `2×–6×` MFG**'ye yükseltir ve oyunun gerçek `HUDLess` kanalını koruyarak sıfır HUD ghosting ile jilet gibi arayüz sunar.

### RDNA 2 (RX 6000) Canlı Hız Profilleri
RDNA 3 ve RDNA 4 kartlar otomatik **`NATIVE`** modunda çalışır. **RDNA 2** kartlarda `[Home]` menüsünde `↑` ile sağ üstteki profile geçip **oyunu kapatmadan anında** seçim yapabilirsiniz:

| Profil | Kullanım | RX 6800 (`1440p` Cyberpunk 2077) | Görüntü kalitesi (PSNR, RDNA 3 HW-WMMA ref.) |
| :--- | :--- | :--- | :--- |
| **`FAST 75%`** *(1440p/1080p varsayılanı)* | En iyi denge: yüksek hız; final pass (`pass190`) tam çözünürlükte çalışır | `3.30 ms`, `2× 207 FPS`, `4× 311 FPS` | SDR `26.05 dB` · Night `27.32 dB` · HDR `19.98 dB` · FastMotion `8.29 dB` |
| **`FAST 50%`** *(4K varsayılanı / `Enter` ile canlı geçiş)* | 4K, `240–360 Hz` `4×–6×` veya RX 6600–6700 XT için maksimum performans | `2.81 ms`, `6× 398 FPS` | SDR `26.96 dB` · Night `24.83 dB` · HDR `19.00 dB` · FastMotion `9.46 dB` |
| **`BALANCED`** | `%100` tam nöral çözünürlükte yüksek hız | `4.36 ms` | SDR `35.28 dB` · Night `35.57 dB` · HDR `36.12 dB` · FastMotion `16.79 dB` |
| **`QUALITY`** | `%100` çözünürlükte doğala çok yakın görüntü kalitesi | `5.76 ms` | SDR `41.23 dB` · Night `39.85 dB` · HDR `39.60 dB` · FastMotion `19.80 dB` |
| **`NATIVE`** | Birebir FP16 referans kalite | `7.14 ms` | SDR `49.32 dB` · Night `49.74 dB` · HDR `48.77 dB` · FastMotion `24.49 dB` |

*Not: Ölçümler 4 sentetik sahnede ve PSNR ile yapılmıştır (`ood_psnr.exe`, `2560×1440`; ayrıntılar: [BENCHMARKS.md](BENCHMARKS.md#3-image-quality-psnr--sustained-1440p-gpu-timing-rx-7800-xt)). SSIM/FLIP ve zamansal kararlılık henüz ölçülmemiştir; `FAST` profillerindeki hız kazancı görüntü kalitesi pahasınadır.*

---

## 2. Oyun İçi Kısayollar

| Tuş | İşlev |
| :--- | :--- |
| **`Home`** *(INI'den `MenuKey` ile değişebilir)* | Oyun içi menüyü aç / kapat (`Auto / 2×–6×`, VRR Cap, Depth-Aware / Halo Guard / Anti-Ghost, 8 tema [varsayılan **`Vice Sunset`**, ayrıca `Fluent`, `Tactical`, `Minimal`, `Compact`, `Classic`, `Crimson`, `Light`], RDNA 2 profili ve **[NoExcuse-SR `v2.1.0+`](https://github.com/versodv/noexcuse-sr)** kuruluysa **`SR Mode: FSR4+ / FSR4-`**) |
| **`↑` / `↓` / `←` / `→` ve `Enter`** | Menüde gezin, mod/VRR/hedef FPS seç veya RDNA 2 profilini canlı değiştir |
| **`F12` / `F9` / `F10` / `F11`** | Hızlı mod kısayolları: **`F12`**=`Auto`, **`F9`**=`2×`, **`F10`**=`3×`, **`F11`**=`4×` (`Shift+F10`=`5×`, `Shift+F11`=`6×`) |
| **`PageUp`** *(veya `F8`)* | Ekranda sürekli kalan tek satırlık FPS + FG gecikme sayacını aç / kapat |
| **`F7`** | Çoklu-mod benchmark kaydını başlat / durdur (CSV + özet rapor kaydeder) |
| **`Home` → `COLLECT LOG`** | Sorun bildirirken paylaşabileceğiniz tek destek dosyasını (`mlfg_log_*.txt`) oluşturur |

---

## 3. Gizlilik, Güvenlik ve Doğrulama

- **Tamamen yerel:** Loglar, benchmark raporları ve `COLLECT LOG` çıktıları bilgisayarınızdan dışarı gönderilmez. İsterseniz `rdna3_mlfg.ini` içinden `Telemetry=0` veya `DisableLog=1` yapabilirsiniz.
- **SHA-256 & VirusTotal:** Tüm sürümler GitHub Actions üzerinde açık kaynak koddan derlenir; her sürümün SHA-256 özetleri ve VirusTotal linkleri [Releases](https://github.com/versodv/noexcuse-fg/releases) sayfasında paylaşılır.

<details>
<summary><b>Geliştiriciler İçin: Kaynak Koddan Derleme</b></summary>

Gereksinimler: Windows 10/11 (x64), MinGW-w64 / w64devkit (`g++`, `windres`) ve `dxc.exe`.

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1
```

Canlı `720p` DX12 SwapChain (`Auto / 2×–6×`) testlerini çalıştırmak için:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1 `
    -OrigDll "C:\resmi_amd_dll_yolu\amd_fidelityfx_framegeneration_dx12.dll" `
    -RunTests
```

</details>
