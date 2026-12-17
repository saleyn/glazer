Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 2,192.9 | 2,531.2 | 1,260.7 | 2,657.9 | 0.83x |
| encode | openrtb | 1,248.1 | 1,273.4 | 737.1 | 1,561.0 | 0.80x |
| encode | small | 781.2 | 802.0 | 559.8 | 821.3 | 0.95x |
| encode | twitter | 3,252.0 | 3,486.8 | 2,085.8 | 4,170.6 | 0.78x |
| encode | twitter2 | 1,941.6 | 2,052.2 | 1,439.9 | 2,346.6 | 0.83x |
|---|---|---|---|---|---|---|
| decode | esad | 728.4 | 618.2 | 617.0 | 762.2 | 0.96x |
| decode | openrtb | 377.0 | 345.7 | 366.2 | 379.9 | 0.99x |
| decode | small | 325.6 | 304.3 | 314.7 | 357.2 | 0.91x |
| decode | twitter | 628.1 | 646.2 | 527.0 | 610.7 | 0.97x |
| decode | twitter2 | 455.1 | 458.4 | 437.3 | 435.0 | 0.99x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 2,416.9 | 16.4 | 718.8 | 305.0 | 3.36x |
| validate | openrtb | 817.4 | 4.3 | 205.2 | 81.4 | 3.98x |
| validate | small | 715.1 | 3.7 | 208.7 | 66.5 | 3.43x |
| validate | twitter | 7,123.5 | 39.5 | 1,341.0 | 703.3 | 5.31x |
| validate | twitter2 | 3,575.5 | 20.1 | 646.7 | 399.0 | 5.53x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 1,126.3 | - | 409.2 | - | 2.75x |
| val_bytes | openrtb | 504.9 | - | 137.1 | - | 3.68x |
| val_bytes | small | 323.9 | - | 139.3 | - | 2.33x |
| val_bytes | twitter | 1,252.3 | - | 434.7 | - | 2.88x |
| val_bytes | twitter2 | 989.4 | - | 270.8 | - | 3.65x |
