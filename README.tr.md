# osdatagen: bir yapay zekâ modeline üzerinde çalıştığı işletim sistemini öğretmek

[![Dataset on Hugging Face](https://img.shields.io/badge/%F0%9F%A4%97%20dataset-osdatagen--corpus-yellow)](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C99](https://img.shields.io/badge/C-99-informational)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20RTOS%20(host%20mode)-lightgrey)

[English](README.md) · Veri seti: [huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)

Bağımlılığı olmayan, C99 ile yazılmış bir veri toplayıcı. Üzerinde çalıştığı işletim sisteminin
kodunu, yapılandırmasını ve belgelerini bir yapay zekâ modeline öğretilecek eğitim verisine
(JSONL) dönüştürür. Bir RTOS ya da başka bir işletim sistemi cihazda koşamıyorsa, aynı araç
geliştirme bilgisayarında o sistemin kaynak ağacı üzerinde "host modu"nda çalışır.

## Mimari

```
            +-------------------- taşınabilir çekirdek (her yerde aynı) --------------------+
 kaynak --> | cscan.c   C/C++ parçalayıcı: fonksiyon, prototip, struct/union/enum, typedef,   |
 ağacı      |           makro + hemen üstündeki yorum; #if koşullarını çalışan sistemin       |
            |           yapılandırmasıyla değerlendirir (CONFIG_*, IS_ENABLED, ==, && ...)  |
 Kconfig -> | kconfig.c seçenek + yardım metni  x  çalışan çekirdeğin değeri (y/m/n)      |
 man -----> | man.c     sistemin kendi biçimleyicisiyle (mandoc / man) metne çevirir         |
            | emit.c    raw / pretrain / chat / prompt biçimleri, tekrar ayıklama, sır filtresi|
            +-------------------------------------------------------------------------------+
                 ^ kimlik, varsayılan kökler, canlı yapılandırma, syscall tablosu, gizlilik
            +----+---------------+------------------+-------------------+------------------+
            | os_linux.c         | os_darwin.c      | os_windows.c      | os_posix.c       |
            | uname, os-release, | uname, sysctl,   | RtlGetVersion,    | BSD, QNX, NuttX..|
            | /lib/modules/..    | SDK başlıkları,  | Windows SDK/WDK   | (uname + elle    |
            | /proc/config.gz,   | Kernel.framework,| başlıkları        |  verilen kökler) |
            | asm-generic unistd | sys/syscall.h    |                   |                  |
            +--------------------+------------------+-------------------+------------------+
            host modu (--target): RTOS / yabancı ağaç, kimlik ve yapılandırma bayraklardan
```

Hangi arka ucun kullanılacağı derleme anında belirlenir (`__linux__`, `__APPLE__`, `_WIN32`,
diğer POSIX sistemler). Bu yüzden aynı kaynak her sistemde derlenir ve o sistemi tanır.

## Derleme

```sh
make                 # Linux / macOS / BSD
make debug           # AddressSanitizer + UBSan
make check           # derle, sonra sentetik test ağacını host modunda çalıştır
# Windows (MSVC):    cl /O2 /Fe:osdatagen.exe src\*.c                       (henüz derlenip denenmedi)
# Windows (MinGW):   x86_64-w64-mingw32-gcc -O2 -o osdatagen.exe src/*.c -lshell32   (henüz denenmedi)
```

## Kullanım

```sh
./osdatagen                          # çalıştığı sistemi anlatır -> osdata_out/
./osdatagen -f chat -o veri          # yalnızca soru-cevap biçimi
./osdatagen -s tam=/yol/linux-source # tam çekirdek kaynağını da ekle
./osdatagen --no-eval                # #if değerlendirmesi kapalı (karşılaştırma için)

# RTOS (host modu): ağaç + derleme yapılandırması
./osdatagen --target Zephyr --target-release 3.7 --target-arch cortex-m4 \
            -s zephyr=~/zephyrproject/zephyr -c build/zephyr/.config -o zephyr_veri
./osdatagen --target FreeRTOS --target-release 11.1 --target-arch cortex-m7 \
            -s kernel=~/FreeRTOS-Kernel -c app/FreeRTOSConfig.h -o freertos_veri
```

`-c` seçeneği Kconfig `.config` dosyasını (`CONFIG_X=y`) ve `#define` biçimindeki başlıkları
(`autoconf.h`, `FreeRTOSConfig.h`) tanır. Örneğin FreeRTOS'taki `#if ( configUSE_TIMERS == 1 )`
blokları gerçek yapılandırmaya göre seçilir.

## Çıktılar

| dosya | içerik | kullanım |
|---|---|---|
| `raw.jsonl` | bütün alanlar: kaynak, tür, sembol, yol, satırlar, lisans, `#if` koşulu, yorum, kod | denetim, özel işleme hattı |
| `pretrain.jsonl` | `{"text": ...}` | sürekli ön eğitim |
| `chat.jsonl` | `{"messages":[system,user,assistant]}` | talimat ince ayarı |
| `prompt.jsonl` | `{"id","prompt"}` | öğretmen modelle etiketleme turu |
| `manifest.json` | sistem kimliği, kökler, sayımlar, atlananlar | izlenebilirlik |

`chat.jsonl` dosyasındaki cevaplar yalnızca sistemde bulunan metinden kurulur: kaynak yorumu,
Kconfig yardımı, man sayfası ve syscall tablosu. Model hiçbir şey uydurmaz. Açıklaması olmayan
kod için soru üretilmez. Bu kodlar `prompt.jsonl` dosyasına gider; sonra bir öğretmen modelle
açıklatılıp aynı `id` ile birleştirilebilir.

Kayıt türleri:
- **code:** fonksiyon, prototip, struct, union, enum, sınıf, typedef ve makro.
- **kconfig:** seçenek, yardım metni ve çalışan çekirdekteki değeri.
- **syscall:** numara, giriş noktası ve prototip.
- **manpage:** man sayfası.
- **osinfo:** sistem kimliği.

## Gizlilik ve güvenlik

- Yalnızca açıkça verilen kökleri ve şu kimlik dosyalarını okur:
  - `/etc/os-release`
  - `/etc/nv_tegra_release`
  - `/etc/lsb-release`
  - `/proc/device-tree/model`
  - `/proc/config.gz`
  - `/boot/config-<sürüm>`
- Ev dizinleri, `/etc`, `/var`, `/proc`, `/sys`, `/dev` ve Windows'ta `C:\Users` kök olarak
  reddedilir. Bunları açmak için `--allow-any-root` gerekir.
- Bilgisayar adı (`nodename`) kaydedilmez.
- Sembolik bağlar ve Windows'taki yeniden ayrıştırma noktaları (junction'lar) izlenmez.
- Dış program yalnızca şunlar için ve kabuk kullanılmadan (`fork` + `execvp`) çalıştırılır:
  `mandoc`, `man`, `zcat` ve macOS'ta `xcrun`.
- Man sayfaları biçimleyiciye verilmeden önce taranır. Kökün dışını gösteren bir `.so` ya da
  dosya okuyan veya komut çalıştıran bir istek (`.sy`, `.pso`, `.cf`, `.mso` vb.) içeren sayfa
  atlanır. Biçimleyici man kökünde çalıştırılır. Bu, düz yazılmış istekler için bir ön taramadır,
  bir kum havuzu (sandbox) değildir.
- Kökün içindeki dosyalar `O_NOFOLLOW` ile ve yalnızca normal dosyaysa okunur. FIFO, aygıt ya da
  sembolik bağ okunmaz. Kökün altındaki özel klasörlere de inilmez.
- Kayıtlara `-c` dosyasının yalnızca adı yazılır. `manifest.json` içinde ev dizini `~` olarak
  gösterilir.
- Özel anahtar, AWS, GitHub ve Slack anahtarı izi taşıyan parçalar atılır.
- Lisans alanı kayıt başına tutulur. Önce dosyadaki SPDX satırına ya da başlıktaki metne bakılır,
  bulunamazsa ağaç düzeyindeki lisans kullanılır. Eğitimde kullanmadan önce lisansları kendiniz
  değerlendirin.

## Doğrulama durumu (0.1.0)

| arka uç | durum |
|---|---|
| Linux | Jetson Nano'da (L4T R32.6.1, gcc 7.5) derlendi ve çalıştırıldı. ASan, UBSan ve LSan temiz. İki çalıştırmanın çıktısı bayt bayt aynı. Bütün satırlar geçerli JSON. |
| macOS | macOS 27'de (clang 21) çalıştırıldı. ASan ve UBSan temiz. |
| host / RTOS | FreeRTOS-Kernel ağacı ve `FreeRTOSConfig.h` ile çalıştırıldı. |
| POSIX (BSD, QNX ...) | Yalnızca sözdizimi denetimi yapıldı (`-fsyntax-only`), çalıştırılmadı. |
| Windows | Derlenmedi ve çalıştırılmadı. Kod yalnızca okunarak gözden geçirildi. |

`#if` değerlendirmesi Jetson'da `gcc -E` ile karşılaştırıldı (`tools/compare_cpp.py`). Ölçüm,
iki yöntemin ayrıştığı 429 başlıktan alfabetik sırayla ilk 60 `include/linux` dosyasını kapsar:

- Değerlendirmenin ürettiği 1314 sembolün 1308'i önişlemci çıktısında da var.
- İlk dal politikasında bu oran 1514'te 1068.

Bu ölçüm, seçilen dalın doğru olup olmadığını sınar. Taramanın hiç bulamadığı sembolleri
saymaz.

## Sınırlar

- Ayrıştırma sözcükseldir, derleyici kullanılmaz. `#if` koşulları yapılandırma, ön tanımlar ve
  aynı dosyadaki makrolarla değerlendirilir. **Başka başlıklarda tanımlanan makrolar bilinmez.**
  Örnek: `NR_CPUS`, `CONFIG_NR_CPUS`'tan türetilir. Karar verilemeyen koşulda ilk dal alınır ve
  kayıt `"pp":"assumed"` olarak işaretlenir.
- Windows'ta işletim sisteminin kaynağı yoktur. Yalnızca SDK ve WDK başlıkları kullanılır.
  Windows syscall numaraları belgelenmez ve her sürümde değişir, bu yüzden çıkarılmaz.
- Çoğu RTOS'ta dosya sistemi ve süreç yoktur. Bu sistemler için host modu kullanılır. POSIX
  katmanı olan sistemlerde (QNX, NuttX, VxWorks RTP) araç `os_posix.c` ile cihazda derlenebilir.
- Jetson'daki `linux-headers` paketinde çekirdeğin `.c` dosyaları yoktur. Tam kaynak NVIDIA'nın
  L4T kaynak paketindedir; indirildikten sonra `-s` ile eklenebilir.

## Lisans

Aracın kodu [MIT lisansı](LICENSE) altındadır. Üretilen veri, alındığı yazılımın lisansını taşır;
her kayıtta bir `license` alanı vardır.
