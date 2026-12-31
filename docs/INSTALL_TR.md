# NoExcuse-FG — Türkçe Kurulum ve Kullanım Rehberi

> [!NOTE]
> **Tek Kişilik Öğrenci Geliştirici & Sıradaki Proje (`NoExcuse-RR`):** NoExcuse ekosistemi tek bir öğrenci geliştirici tarafından boş zamanlarımda geliştirilip sürdürülüyor. Yakında AMD RDNA kartlar için **NoExcuse-RR** (**Ray Regeneration**) projesine başlamayı planlıyorum. NoExcuse-FG işinize yaradıysa ve geliştirme/test sürecine katkı sunmak isterseniz **[GitHub Sponsors](https://github.com/sponsors/versodv)** veya **[Buy Me a Coffee](https://buymeacoffee.com/umutcancil)** üzerinden destek olabilirsiniz — desteğiniz gerçekten çok değerli, teşekkürler!

**NoExcuse-FG**, **AMD RDNA 4 (`RX 9000`)**, **RDNA 3 / 3.5 (`RX 7000`, ROG Ally vb.)** ve **RDNA 2 (`RX 6000`)** ekran kartlarında OptiScaler gerekmeden **FSR 4.0.2 ML Frame Generation**, kesintisiz **Adaptive (`1.0×–6.0×`) / `2×–6×` Multi-Frame Generation** ve yerleşik **QueueCut** düşük gecikme kontrolü sunar.

> [!CAUTION]
> **Sadece Tek Oyunculu (Single-Player) Oyunlar İçindir:** EAC, BattlEye, Ricochet, Vanguard, VAC gibi Anti-Cheat korumalı çevrimiçi / çok oyunculu oyunlarda **kesinlikle kullanmayın**; hesabınız yasaklanabilir.

> [!IMPORTANT]
> **Sıfır AMD Dosyası:** İndirdiğiniz arşivde hiçbir AMD DLL'i veya tescilli shader bulunmaz. RDNA 4 kartlarda shader derlemesi gerekmez; RDNA 3 ve RDNA 2 için gereken yerel paketler ilk kurulumda kendi bilgisayarınızdaki resmi AMD FSR 4.0.2 DLL'inden tek seferlik otomatik oluşturulur.

---

## 1. Hızlı Kurulum

### Seçenek A — Önerilen: [NoExcuse Launcher](https://github.com/versodv/noexcuse-launcher)
**[NoExcuse Launcher](https://github.com/versodv/noexcuse-launcher/releases/latest)** uygulamasını indirip açın, oyunlarınızdan birini seçin, **NoExcuse-FG** (isterseniz **NoExcuse-SR** ile birlikte) kutucuğunu işaretleyip **Kur / Güncelle** butonuna tıklayın. Güncellemeler, yedekleme, SHA-256 doğrulama ve ayarlar otomatik yönetilir.

### Seçenek B — Manuel ZIP ile Kurulum (3 Adım)
1. **[Son Sürüm (Releases)](https://github.com/versodv/noexcuse-fg/releases/latest)** sayfasından en güncel release `.zip` dosyasını indirin ve bir klasöre çıkarın (ör. `C:\NoExcuse\`).
2. **`install_game.bat`** dosyasına çift tıklayın (veya oyun klasörünü üzerine sürükleyin):
   - **İlk kurulum (bilgisayarda 1 kez, otomatik):** RDNA 4 kartlarda shader derlemesi atlanır. RDNA 3 ve RDNA 2 kartlarda resmi AMD FSR 4.0.2 DLL'i otomatik bulunur (veya indirmenize yardımcı olunur) ve yerel shader önbelleği bir kez hazırlanır.
   - **Oyun kurulumu:** Otomatik bulunan listeden oyununuzu seçin (Steam, Epic, GOG, Xbox veya herhangi bir klasör). Orijinal dosyalar güvenle yedeklenir; istediğiniz zaman **`uninstall_game.bat`** ile tek tıkla kaldırabilirsiniz.
3. **Oyunu açın:** Grafik ayarlarından **FSR 3.1 Frame Generation**'ı açın ve oyun içinde **`Home`** tuşuna basın!

### Seçenek C — Linux / Proton (`vkd3d-proton` + Mesa RADV)
Oyunun `.exe` dosyasının bulunduğu klasörde manuel kurulum yapılır:
1. Orijinal `amd_fidelityfx_framegeneration_dx12.dll` dosyasını `amd_fidelityfx_framegeneration_dx12.dll.old` olarak yeniden adlandırın.
2. Release ZIP içindeki `amd_fidelityfx_framegeneration_dx12.dll` ile `rdna3_mlfg.ini` dosyalarını ve kendi resmi AMD FSR 4.0.2 DLL'inizi `fsr402_core.dll` adıyla oyun klasörüne kopyalayın.
3. **RDNA 4 (`RX 9000`):** Doğal FP8 çalışır — yerel shader paketi veya ekstra Steam başlatma seçeneği gerekmez.
4. **RDNA 3 / 3.5 (`RX 7000` ve el konsolu APU'ları):** `vkd3d-proton` üzerinden doğal FP8 WMMA için Steam başlatma seçeneklerine şunu ekleyin (yerel shader paketi gerekmez):
   ```bash
   DXIL_SPIRV_CONFIG=wmma_rdna3_workaround %command%
   ```
   Alternatif olarak yerel FP16 island paketini kullanmak isterseniz (veya eski `vkd3d-proton`/Mesa sürümündeyseniz), aşağıdaki `scripts/setup_shaders.sh` çıktısındaki `rdna3_island.bin` dosyasını `fsr402_core.dll` yanına kopyalayabilirsiniz.
5. **RDNA 2 (`RX 6000`):** Wine gerekmeden yerel shader paketlerini doğrudan Linux'ta derleyin (`g++`, `curl` ve `tar` gerekir). `scripts/setup_shaders.sh` Windows release ZIP'inde değil repoda bulunduğu için repoyu bir kez klonlayıp çalıştırın:
   ```bash
   git clone https://github.com/versodv/NoExcuse-FG.git
   cd NoExcuse-FG
   scripts/setup_shaders.sh /path/to/official/amd_fidelityfx_framegeneration_dx12.dll ./packs
   ```
   Ardından oluşan `rdna2_*.bin` dosyalarını `fsr402_core.dll` yanına kopyalayın *(aynı paketler tüm oyunlarda tekrar kullanılabilir)*.

> [!IMPORTANT]
> **Önemli (*Cyberpunk 2077* vb.):** Oyun ayarlarında hem **FSR 3.1 Frame Generation** hem de **FSR 4 Frame Generation** varsa **her zaman FSR 3.1 Frame Generation** seçin. NoExcuse-FG bunu arka planda otomatik olarak **FSR 4.0.2 MLFG + `Auto / 2×–6×` MFG**'ye yükseltir ve oyunun gerçek `HUDLess` kanalını koruyarak sıfır HUD ghosting sunar.

---

## 2. Öne Çıkan Özellikler

- **Adaptive FG (`1.0×–6.0×`, `Auto` Varsayılanı):** Monitörünüzün VRR limitine veya hedef FPS değerine kesintisiz ara çarpanlarla (ör. `2.55×`, `3.64×`) kilitlenir. Dilerseniz `[Home]` menüsünden klasik tam sayı `Step` veya sabit **`2×–6×`** moduna anında geçebilirsiniz.
- **Yerleşik QueueCut (`NoExcuse-QC`):** Doğal AMD Anti-Lag 2 bulunmayan DX12 oyunlarda render kuyruğu gecikmesini otomatik düşürür; doğal Anti-Lag 2 aktif olan oyunlarda çakışma olmaması için otomatik olarak devre dışı (`NativeAL2`, `0.00 ms`) kalır.
- **12 Temalı `[Home]` Menüsü:** Oyun kapanmadan tüm FG, QueueCut, RDNA 2 profil ve (kuruluysa) **NoExcuse-SR** ayarlarını canlı değiştirebilirsiniz.
- **İsteğe Bağlı OptiScaler v10+ Desteği:** Bağımsız kurulumda OptiScaler gerekmez; sadece DLSS veya eski FSR 3.0 destekli oyunlarda OptiScaler v10+ eklentisi (`[Insert]` → `PLUGINS → NoExcuse-FG`) olarak kullanılabilir.

> [!TIP]
> **OptiScaler v10+ ile kullanıyorsanız:** Oyun içi ayarlardan **FSR Frame Generation** yerine **DLSS Frame Generation** (`FGInput = DLSSG` → `FGOutput = FSRFG`, `Provider = NoExcuse-FG`) seçmeniz önerilir. Bu yol OptiScaler'ın FSR-input kaynaklı HUD bozulmalarını ve Anti-Lag 2 / Reflex pacing çakışmalarını önleyerek temiz HUDless ve akıcı kare zamanlaması sağlar.

### RDNA 2 (`RX 6000`) Canlı Hız Profilleri
RDNA 3 ve RDNA 4 kartlar otomatik **`NATIVE`** modunda çalışır. **RDNA 2** kartlarda `[Home]` menüsünden **oyunu kapatmadan** 5 profil arasında geçiş yapabilirsiniz:

| Profil | Kullanım | RX 6800 (`1440p` Cyberpunk 2077) |
| :--- | :--- | :--- |
| **`FAST 75%`** *(1440p/1080p varsayılanı)* | En iyi günlük denge — yüksek hız, final pass tam çözünürlükte | `3.30 ms` (`2×`: `207 FPS` · `4×`: `311 FPS`) |
| **`FAST 50%`** *(4K varsayılanı)* | 4K, `240–360 Hz` veya RX 6600–6700 XT için maksimum FPS | `2.81 ms` (`2×`: `245 FPS` · `6×`: `398 FPS`) |
| **`BALANCED`** | `%100` tam nöral çözünürlükte yüksek hız | `4.36 ms` (`2×`: `169 FPS`) |
| **`QUALITY`** | `%100` çözünürlükte doğala çok yakın görüntü kalitesi | `5.76 ms` (`2×`: `150 FPS`) |
| **`NATIVE`** | Birebir FP16 referans kalite | `7.14 ms` (`2×`: `143 FPS`) |

---

## 3. Oyun İçi Kısayollar

| Tuş | İşlev |
| :--- | :--- |
| **`Home`** *(INI'den `MenuKey` ile değişebilir)* | Oyun içi menüyü aç / kapat (`Auto / 2×–6×`, VRR Cap, QueueCut, Depth-Aware / Halo Guard / Anti-Ghost, 12 tema, RDNA 2 profili ve **NoExcuse-SR** ayarları) |
| **`↑` / `↓` / `←` / `→` ve `Enter`** | Menüde gezin ve ayarları canlı değiştir |
| **`F12` / `F9` / `F10` / `F11`** | Hızlı modlar: **`F12`**=`Auto`, **`F9`**=`2×`, **`F10`**=`3×`, **`F11`**=`4×` (`Shift+F10`=`5×`, `Shift+F11`=`6×`) |
| **`PageUp`** *(veya `F8`)* | Tek satırlık canlı FPS + FG gecikme sayacını aç / kapat |
| **`F7`** | Benchmark kaydını başlat / durdur (CSV + özet rapor kaydeder) |
| **`Home` → `COLLECT LOG`** | Sorun bildirirken paylaşabileceğiniz tek destek dosyasını oluşturur |

---

## 4. Bilinen Sorunlar

- **Ray-Traced Shadows (Işın İzlemeli Gölgeler):** RT Shadows açık oyunlarda (ör. *Cyberpunk 2077* RT Psycho), hareketli ışın izlemeli gölgeler 3B hareket vektörü taşımadığı için üretilen karelerde zaman zaman iz bırakma / ghosting görülebilir.

---

## 5. Gizlilik ve Güvenlik

- **Tamamen yerel:** Loglar, benchmark raporları ve `COLLECT LOG` dosyaları bilgisayarınızdan dışarı gönderilmez.
- **SHA-256 Doğrulama:** Tüm sürümler GitHub Actions üzerinde kaynak koddan derlenir ve her sürümde `SHA256SUMS.txt` paylaşılır.
- **Sorun Giderme & SSS:** [Troubleshooting & FAQ](https://github.com/versodv/noexcuse-launcher/blob/main/docs/TROUBLESHOOTING.md)
