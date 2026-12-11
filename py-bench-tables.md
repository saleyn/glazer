Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 2,259.0 | 2,517.0 | 1,202.0 | 2,622.2 | 0.86x |
| encode | openrtb | 1,222.7 | 1,287.5 | 749.3 | 1,513.5 | 0.81x |
| encode | small | 777.1 | 799.1 | 557.6 | 812.0 | 0.96x |
| encode | twitter | 3,221.3 | 3,770.6 | 2,208.4 | 4,619.8 | 0.70x |
| encode | twitter2 | 2,027.7 | 2,124.3 | 1,408.9 | 2,471.4 | 0.82x |
|---|---|---|---|---|---|---|
| decode | esad | 740.3 | 598.8 | 608.8 | 761.7 | 0.97x |
| decode | openrtb | 386.4 | 354.3 | 371.6 | 411.2 | 0.94x |
| decode | small | 319.7 | 306.6 | 326.8 | 343.5 | 0.93x |
| decode | twitter | 626.9 | 640.6 | 528.6 | 615.1 | 0.98x |
| decode | twitter2 | 454.6 | 458.8 | 439.2 | 434.0 | 0.99x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 2,411.3 | 16.0 | 714.8 | 304.1 | 3.37x |
| validate | openrtb | 808.8 | 4.1 | 204.1 | 81.4 | 3.96x |
| validate | small | 679.8 | 3.6 | 203.5 | 66.0 | 3.34x |
| validate | twitter | 7,315.1 | 39.7 | 1,352.0 | 712.1 | 5.41x |
| validate | twitter2 | 3,679.5 | 20.2 | 651.8 | 401.8 | 5.65x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 1,094.4 | - | 388.2 | - | 2.82x |
| val_bytes | openrtb | 493.6 | - | 130.7 | - | 3.78x |
| val_bytes | small | 324.6 | - | 135.2 | - | 2.40x |
| val_bytes | twitter | 1,252.1 | - | 426.9 | - | 2.93x |
| val_bytes | twitter2 | 992.0 | - | 262.8 | - | 3.77x |
