# Сервер: Mosquitto и Home Assistant на Ubuntu Server

Брокер Mosquitto ставится пакетом Ubuntu и работает как служба. Home Assistant
работает в контейнере Docker с сетью хоста, поэтому брокер для него — это
`127.0.0.1`. Файлы настроек лежат рядом с этой инструкцией.

Ниже `<сервер>` — адрес сервера в сети. Адрес временный, поэтому сначала
закрепите его: в MikroTik это **IP → DHCP Server → Leases → Make Static**.
Узлы не умеют искать сервер по имени `.local`, им нужен постоянный адрес.

## 1. Скопировать файлы на сервер

С ноутбука, из папки `voltronic-node`:

```bash
scp -r server neo@<сервер>:~/solar-server
```

## 2. Mosquitto

Установщик Ubuntu Server предлагает Mosquitto в виде snap. Признак: порт 1883
слушается, а папки `/etc/mosquitto` нет. Такой snap читает настройки только из
`/var/snap/mosquitto/common`, поэтому его лучше заменить пакетом:

```bash
snap list mosquitto && sudo snap remove --purge mosquitto
```

```bash
sudo apt update && sudo apt install -y mosquitto mosquitto-clients
sudo cp ~/solar-server/mosquitto/solar.conf /etc/mosquitto/conf.d/solar.conf
sudo cp ~/solar-server/mosquitto/acl /etc/mosquitto/acl
```

Пользователи: один для Home Assistant и по одному на каждый узел. Имя узла
должно совпадать с «Node name» из menuconfig: правила доступа пускают узел
только в его собственные темы `solar/<имя узла>/…`. Команда спросит пароль
дважды; ключ `-c` создаёт файл, поэтому он только у первой команды.

```bash
sudo mosquitto_passwd -c /etc/mosquitto/passwd homeassistant
sudo mosquitto_passwd /etc/mosquitto/passwd inverter-node-1
sudo chown mosquitto:mosquitto /etc/mosquitto/passwd /etc/mosquitto/acl
sudo chmod 600 /etc/mosquitto/passwd /etc/mosquitto/acl
sudo systemctl enable --now mosquitto && sudo systemctl restart mosquitto
sudo systemctl status mosquitto --no-pager
```

Если включён межсетевой экран (`sudo ufw status`), откройте порты только для
локальной сети (подставьте свою):

```bash
sudo ufw allow from 192.168.77.0/24 to any port 1883 proto tcp
sudo ufw allow from 192.168.77.0/24 to any port 8123 proto tcp
```

Проверка: в одном окне подписка, во втором — сообщение.

```bash
mosquitto_sub -h 127.0.0.1 -u homeassistant -P 'пароль' -t 'solar/#' -v
```

```bash
mosquitto_pub -h 127.0.0.1 -u inverter-node-1 -P 'пароль' -t 'solar/inverter-node-1/test' -m hello
```

В первом окне должно появиться `solar/inverter-node-1/test hello`. Тот же
`mosquitto_pub` в чужую тему, например `solar/inverter-node-2/test`, брокер
молча отбросит: так работают правила доступа. Пароль в командной строке
остаётся в истории оболочки, поэтому начните такую команду с пробела.

## 3. Home Assistant

Docker из пакетов Ubuntu:

```bash
sudo apt install -y docker.io docker-compose-v2
sudo mkdir -p /opt/homeassistant/config
sudo cp ~/solar-server/homeassistant/compose.yaml /opt/homeassistant/
sudo docker compose -f /opt/homeassistant/compose.yaml up -d
sudo docker logs -f homeassistant
```

Через минуту-две откройте в браузере `http://<сервер>:8123` и создайте
учётную запись администратора.

## 4. Подключить Home Assistant к брокеру

**Настройки → Устройства и службы → Добавить интеграцию → MQTT**:

| Поле | Значение |
| --- | --- |
| Брокер | `127.0.0.1` |
| Порт | `1883` |
| Пользователь | `homeassistant` |
| Пароль | пароль из шага 2 |

## 5. Датчики инвертора

Пока узел не умеет сам объявлять датчики, их можно описать вручную:

```bash
sudo cp ~/solar-server/homeassistant/mqtt.yaml /opt/homeassistant/config/
echo 'mqtt: !include mqtt.yaml' | sudo tee -a /opt/homeassistant/config/configuration.yaml
sudo docker restart homeassistant
```

Появятся заряд и напряжение батареи, мощность выхода, режим инвертора на
канале A и уровень сигнала Wi-Fi узла. Если ответов нет больше цикла, датчики
станут «недоступны», а не застынут на последнем значении.

## 6. Узел

В `idf.py menuconfig` → **Voltronic node**:

| Поле | Значение |
| --- | --- |
| Node name | `inverter-node-1` |
| MQTT → Broker URI | `mqtt://<сервер>:1883` |
| MQTT → User name | `inverter-node-1` |
| MQTT → Password | пароль узла из шага 2 |

## Безопасность

- MQTT без шифрования. Пароли и данные идут по сети открытым текстом. Если
  узлы подключены к открытой гостевой сети гостиницы, любой гость с ноутбуком
  может их перехватить. Узлы и сервер лучше вынести в отдельную сеть (свой
  SSID с паролем WPA2 или отдельный VLAN на MikroTik), а гостевую сеть от неё
  отделить. Шифрование TLS на порту 8883 можно добавить позже.
- Порты 1883 и 8123 не пробрасывайте в интернет. Для удалённого доступа к
  Home Assistant лучше VPN (WireGuard есть в MikroTik).
