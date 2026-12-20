# Smart Water Conservation System

ESP32 → (Wi-Fi, HTTP) → `server.py` (Python + SQLite) → web dashboard. No internet and no `pip install` needed.

## Donanımsız deneme

```powershell
py server.py --db demo.db
```
İkinci terminalde:
```powershell
py simulator.py
```
Tarayıcı: http://127.0.0.1:8000

## Gerçek donanım

1. Telefonun hotspot'unu aç (2.4 GHz). Laptop ve ESP32 aynı hotspot'a bağlansın.
2. `py server.py` çalıştır, yazdırdığı `http://<IP>:8000` adresini not al.
3. `esp32/smart_water/smart_water.ino` içinde `WIFI_SSID`, `WIFI_PASS`, `SERVER_URL` satırlarını doldur.
4. Arduino IDE: Boards Manager'dan "esp32 by Espressif Systems" kur, kart "ESP32 Dev Module", yükle.
5. Serial Monitor (115200) IR, röle, pulse ve IP bilgisini gösterir.
6. Windows güvenlik duvarı sorarsa Python'a özel/ortak ağ için izin ver.

## Güç vermeden önce

- Taban alüminyum: röle kartının ve modüllerin alt lehimleri metale değmesin (bant veya yükseltici).
- Buck çıkışını multimetreyle 5.0 V'a ayarla, sonra ESP32'ye bağla.
- ESP32 GND, röle GND, buck GND ve 12 V eksi ucu ortak olsun.
- Röle jumper'ları H konumunda (kod HIGH tetiklemeye göre).
- ESP32'yi USB'den beslerken VIN'e buck 5 V'unu bağlama.
- T parçasının açık ağzını tıpala; elektronik suyun altında kalmasın.

## Test sırası

1. Susuz: IR'ye el tut, iki röle tıklamalı. (5 sn akış olmazsa "NO FLOW" alarmı normal.)
2. Sulu: el tut, su aksın, panelde L/min görünsün.
3. Kalibrasyon: paneldeki 3 adım, ölçü kabıyla.
4. Sızıntı testi: T tıpalıyken "passed"; tıpayı açınca (bardak tut) "failed".
5. Tasarruf raporu: birkaç kez manuel (Start water / Close valve), birkaç kez otomatik kullan.

## Sınırlar (raporda dürüstçe yaz)

- Basınç sensörü yok; sızıntı yalnızca debi sensöründen anlaşılıyor.
- Sızıntı testi, debi sensörü ile vana arasındaki kaçağı yakalar.
- Panelde şifre yok: aynı Wi-Fi'daki herkes kontrol edebilir.
