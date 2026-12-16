# 18650 Capacity Tester

Arduino Nano로 만든 18650 셀 용량 측정기입니다. 완충한 셀을 5Ω 저항으로 방전시키면서 1초마다 전류를 재서 더하고, 셀 전압이 3.0V가 되면 MOSFET을 꺼서 mAh와 Wh를 출력합니다. 2500mAh 셀이면 약 4시간 걸립니다.

![배선도](docs/wiring.svg)

## 스케치

| 폴더 | 용도 | 상태 |
| --- | --- | --- |
| `wiring_check` | 측정 전에 MOSFET과 A0·A1 배선 점검 | 실제 보드에서 확인 (셀 없음 감지는 이후 추가) |
| `capacity_tester` | 용량 측정, Serial 출력 | 실제 보드에서 약 690mA 방전 확인. 3.0V 자동 종료는 시뮬레이션으로만 확인 |
| `capacity_tester_lcd` | 위와 같고 20x4 I2C LCD에도 표시 | 시뮬레이션으로만 확인 |

`capacity_tester_lcd`는 Arduino Library Manager의 **LiquidCrystal I2C** (Frank de Brabander)가 필요합니다.

## 부품 (채널 1개)

| 부품 | 수량 |
| --- | --- |
| Arduino Nano (ATmega328P) | 1 |
| 10Ω 10W 저항 (병렬로 5Ω) | 2 |
| D4184 MOSFET 모듈 (PC817 optocoupler 내장) | 1 |
| Boost converter (MT3608 계열), 10V로 조정 | 1 |
| 10kΩ 저항 | 2 |
| 18650 홀더 | 1 |
| 20x4 LCD + PCF8574T I2C 보드 (선택) | 1 |

## 배선

| 연결 | 채널 1 | 채널 2 (선택) |
| --- | --- | --- |
| 셀(+) → 10kΩ → | A0 | A2 |
| LOAD → 10kΩ → | A1 | A3 |
| 모듈 PWM | D9 | D10 |
| 모듈 + | Boost converter VOUT+ (10V) | 같은 VOUT+ |
| 모듈 −, 모듈 GND, 셀(−) | Nano GND | Nano GND |

- Boost converter: VIN+ → Nano 5V, VIN−·VOUT− → GND
- 방전 경로: 셀(+) → 5Ω → LOAD, 모듈 − → 셀(−). 굵고 짧은 선을 씁니다.
- LCD: VCC → Nano 5V, GND → GND, SDA → A4, SCL → A5

### 모듈 +에 10V를 넣는 이유

이 모듈은 + 전압을 절반으로 나눠 gate에 보냅니다.

| 모듈 + | gate | LOAD와 − 사이 (방전 중) |
| --- | --- | --- |
| 5V | 2.5V | 1.4V, MOSFET이 덜 켜짐 |
| 10V | 약 5V | A1 기준 0.10V, 정상 |

## 사용법

1. 모듈을 연결하기 전에 boost converter 출력을 10V로 맞춥니다.
2. Nano 5V 핀 전압을 재서 `VCC_VOLTS`에, 병렬 저항의 실제 값을 재서 `R_OHMS`에 넣습니다.
3. `wiring_check`를 올리고 셀을 끼워 `[OK]`가 나오는지 확인한 뒤 셀을 뺍니다.
4. 셀을 뺀 상태에서 `capacity_tester`를 올리고 Serial Monitor를 115200으로 엽니다.
5. 4.2V로 완충한 셀을 끼우면 약 5초 뒤 시작합니다.
6. `DONE`이 나오면 셀을 빼고 충전합니다.

셀 2개를 동시에 재려면 `CHANNELS`를 2로 바꿉니다.

```
CH1: start
CH1: 3.728 V, 690 mA, 2 mAh, 0.01 Wh, 0.1 min
```

Serial Monitor를 다시 열거나 새로 업로드하면 Nano가 리셋되어 누적값이 사라집니다.

## 안전

- **10V 출력은 Nano의 어떤 핀에도 닿으면 안 됩니다.**
- **두 셀의 (+)끼리 연결하지 않습니다.**
- 찌그러짐, 누액, 부풀음이 있거나 2.0V 아래로 떨어진 셀은 쓰지 않습니다.
- 저항이 많이 뜨거워집니다. 타지 않는 바닥 위에서 하고 자리를 비우지 않습니다.
- 측정이 끝난 셀은 바로 뺍니다.

## License

[MIT](LICENSE)
