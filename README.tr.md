# osdatagen — hedefin kendi kodundan güvenlik ajanı SFT'si

[![Hugging Face veri seti](https://img.shields.io/badge/%F0%9F%A4%97%20veri%20seti-osdatagen--corpus-yellow)](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
[![Lisans: MIT](https://img.shields.io/badge/lisans-MIT-blue.svg)](LICENSE)

[English](README.md) · **Veri seti:** [huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)

Bir hedefin kendi kodunu, **güvenlik denetçisi bir model** için denetimli ince-ayar (SFT)
verisine çeviren boru hattı. Üretilen model; bir fonksiyonu, struct'ı veya enum'ı bir
güvenlik gözüyle açıklar: güvenilmeyen girdi nereden giriyor, bellek nasıl yönetiliyor,
hangi kilitleme/referans sayımı/nesne ömrü söz konusu. Siz bir **öğretmen modeli**
verirsiniz; boru hattı hedefin kodunu çıkarır, öğretmene her parçayı **koda dayalı**
açıklatır ve sohbet biçiminde SFT örnekleri yazar. Öğretmene koda bağlı kalması ve zafiyet
uydurmaması söylenir; bu bir talimattır, garanti değildir. Eğitimden önce örnekleri inceleyin.

## İki çıkarım motoru

**Kaynak — bugün çalışıyor.** `osdatagen`, bir C/C++ kaynak ağacını fonksiyon, struct,
enum, makro ve prototiplere ayıran, bağımlılıksız bir C99 aracı; `#if`'leri hedefin
**gerçek derleme yapılandırmasına** göre çözer (`CONFIG_*`, `IS_ENABLED()`, ...). İlk güvenlik
hedefleri, bir NVIDIA Jetson Nano üstünde ve o cihazın çekirdek yapılandırmasıyla çıkarılan
Linux `net/bluetooth` ve `net/` kodudur.

**İkili / REA — yol haritası.** Hedefin kaynağı yoksa — ör. **Windows ağ** tarafı, elde
yalnızca derlenmiş `.sys`/`.dll` varken — aynı boru hattı ikiliyi
[REA / rea.tools](https://github.com/morluto/rea) (Ghidra tabanlı) ile çözüp çıkan
pseudocode'u aynı öğretmen aşamasına verecek. **Henüz yapılmadı.**

> **Açık kaynak tersine mühendislik istemez.** Linux `net/` için orijinal `.c` kaynaklarını
> doğrudan okuduk — decompile çıktısından daha temiz ve eksiksiz. REA yalnızca *kapalı*
> durumda, kaynak yokken ve elde sadece derlenmiş ikili varken gereklidir.

## Boru hattı

1. **Çıkar** — kaynak (`osdatagen`, bugün) veya ikili (REA, yol haritası) → `{symbol, kind,
   code, path}` kayıtları; `#if`'ler gerçek yapılandırmaya göre çözülmüş.
2. **İste** — kayıt başına, güvenlik denetçisi promptu.
3. **Öğretmen** — OpenAI uyumlu öğretmen modeli her kaydı koda dayalı açıklar
   (`tools/teacher_sft.py`).
4. **Yaz** — ince-ayara hazır sohbet SFT JSONL'i `{system, user, assistant}`.

## Yol haritası

- [ ] Kaynaksız hedefler için REA ikili motoru (Ghidra)
- [ ] Tek dosya **Windows `.exe`**: bir alan seç (ör. "Windows network"), öğretmen modeli
      ver, SFT al
- [x] Gerçek düzeltmelerden ve CVE kayıtlarından önce/sonra eğitim çiftleri (`net/bluetooth`, yayında)
- [ ] Aynısı `net/`'in geri kalanı için, betikleri bu depoda olacak şekilde

## Veri seti

[huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
**Yayında: gerçek `net/bluetooth` düzeltmelerinden üretilmiş 2.278 güvenlik incelemesi örneği**
(İngilizce); 618 düzeltme commit'i ve 292 CVE içerir.

| etiket | örnek ne soruyor | eğitim | test |
|---|---|---:|---:|
| `vulnerable` | fonksiyonun düzeltmeden önceki hâlini incele | 695 | 93 |
| `fixed` | aynı soru, düzeltmeden sonraki hâli | 599 | 90 |
| `patch` | düzeltmeyi unified diff olarak yaz (yanıt, gerçek upstream değişikliğidir) | 705 | 96 |

Test kümesi en yeni düzeltmelerden oluşur; eğitimle ortak fonksiyon adı, commit veya CVE yoktur.

Kullanmadan önce bilin:

- `vulnerable`, "düzeltmeden önceki kod" demektir. Sıradan hatalarla güvenlik açıkları **ayrılmamıştır**.
- İncelemeleri, commit mesajını ve diff'i gören bir öğretmen model yazdı. Yalnızca birkaçı upstream
  düzeltmesiyle karşılaştırıldı; bazı yanıtlar yanlış olabilir.

Yöntem, kontroller ve sınırlar veri kartında anlatılıyor. Sırada aynı yöntemin `net/`'in geri
kalanına uygulanması var (planlandı).

**Neden "her fonksiyonu açıkla" yerine düzeltmeler?** İlk denemede öğretmen, aşağıdaki aşamadaki gibi,
`net/bluetooth` fonksiyonlarını tek tek açıkladı. Yanıtların çoğu, bilinen hatası olan fonksiyonlar dahil, koda
"doğru" dedi; bu yüzden o çıktı yayımlanmadı. Düzeltme tabanlı örnekleri üreten betikler henüz bu
depoda değil.

## Öğretmen aşaması

```sh
export OPENAI_BASE_URL=https://uc-nokta/v1
export OPENAI_API_KEY=...                 # yalnızca ortamdan okunur; çıktıya asla yazılmaz
export TEACHER_MODEL=model-adi
export DOMAIN="the Linux kernel networking stack (net/)"
python3 tools/teacher_sft.py out_net/raw.jsonl net_security_sft.jsonl
```

Bu aşama kodu açıklar, zafiyet bulmaz; çıktısındaki "doğru görünüyor" ifadesini güvenlik kararı
saymayın.

Çalışma **kaldığı yerden sürdürülebilir**: tekrar çalıştırınca yalnızca eksik kayıtlar
etiketlenir. Token sınırına takılan yanıt daha büyük bütçeyle yeniden istenir, yarım haliyle
yazılmaz. Seçilen kayıtların kodu, verdiğiniz uç noktaya gönderilir.

## osdatagen (kaynak motoru) ayrıntıları

Derleme, kullanım, çıktı biçimleri, gizlilik/güvenlik önlemleri, doğrulama durumu ve
sınırlamalar için İngilizce [README.md](README.md)'ye bakın. Araç bağımlılıksız C99'dur;
`make` ile Linux/macOS/BSD üstünde derlenir, RTOS için host modunda (`--target`) çalışır.

## Lisans

Araç kodu [MIT](LICENSE). Üretilen veri, çıkarıldığı yazılımın lisanslarını taşır; her kayıt
bir `license` alanı içerir.
