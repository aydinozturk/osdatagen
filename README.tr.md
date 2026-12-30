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
- [ ] CVE / `Fixes:` geçmişinden zafiyetli↔yamalı eğitim çiftleri

## Veri seti

[huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
**Durum: güvenlik SFT'si henüz yayında değil.** Sayfada hâlâ eski, genel işletim sistemi
verisi var (Jetson Nano Linux ve FreeRTOS). Yerine şunlar gelecek:

| küme | etiketlenecek fonksiyon, struct ve enum | durum |
|---|---|---|
| `net/bluetooth` | 2.191 | öğretmen turu sürüyor |
| `net/` (core, IPv4/IPv6, netfilter, bridge, sched, ...) | 30.399 | çıkarıldı, öğretmen turu başlamadı |

Kod, kernel.org'daki ana hat 4.9.253 kaynağıdır; `#if`'ler Jetson Nano'nun (L4T R32.6.1)
yapılandırmasına göre çözülür. NVIDIA'nın yamalı ağacı değildir. Makefile'lar okunmadığı için
`net/`, bu cihazda derlenmeyen protokolleri de içerir. Yanıtları model üretir, elle
incelenmemiştir.

## Öğretmen aşaması

```sh
export OPENAI_BASE_URL=https://uc-nokta/v1
export OPENAI_API_KEY=...                 # yalnızca ortamdan okunur; çıktıya asla yazılmaz
export TEACHER_MODEL=model-adi
export DOMAIN="the Linux kernel networking stack (net/)"
python3 tools/teacher_sft.py out_net/raw.jsonl net_security_sft.jsonl
```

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
