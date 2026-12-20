Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 1,802.8 | 2,226.0 | 1,040.0 | 2,060.8 | 0.81x |
| encode | openrtb | 978.6 | 925.7 | 639.1 | 1,213.8 | 0.81x |
| encode | small | 625.7 | 604.9 | 415.6 | 611.7 | 1.02x |
| encode | twitter | 3,279.0 | 3,454.2 | 1,939.4 | 4,127.8 | 0.79x |
| encode | twitter2 | 2,061.1 | 2,158.8 | 1,288.1 | 2,506.2 | 0.82x |
|---|---|---|---|---|---|---|
| decode | esad | 565.9 | 513.6 | 557.0 | 675.8 | 0.84x |
| decode | openrtb | 308.2 | 283.0 | 317.4 | 364.4 | 0.85x |
| decode | small | 285.3 | 259.3 | 288.6 | 305.5 | 0.93x |
| decode | twitter | 568.5 | 574.8 | 503.8 | 600.4 | 0.95x |
| decode | twitter2 | 402.8 | 412.1 | 402.1 | 434.3 | 0.93x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 2,079.5 | 14.0 | 543.9 | 266.3 | 3.82x |
| validate | openrtb | 687.4 | 3.6 | 171.8 | 70.7 | 4.00x |
| validate | small | 618.4 | 3.1 | 159.2 | 62.7 | 3.89x |
| validate | twitter | 6,524.0 | 32.6 | 1,083.2 | 607.6 | 6.02x |
| validate | twitter2 | 2,992.5 | 16.7 | 516.4 | 344.9 | 5.80x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 1,076.2 | - | 328.2 | - | 3.28x |
| val_bytes | openrtb | 463.0 | - | 118.5 | - | 3.91x |
| val_bytes | small | 328.4 | - | 106.5 | - | 3.08x |
| val_bytes | twitter | 1,245.7 | - | 403.2 | - | 3.09x |
| val_bytes | twitter2 | 904.2 | - | 254.9 | - | 3.55x |
