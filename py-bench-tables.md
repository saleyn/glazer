Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 2,858.9 | 3,642.0 | 1,771.9 | 3,511.8 | 0.78x |
| encode | openrtb | 1,650.3 | 1,875.8 | 1,104.0 | 2,110.7 | 0.78x |
| encode | small | 921.8 | 832.2 | 631.4 | 1,048.7 | 0.88x |
| encode | twitter | 4,491.1 | 4,979.4 | 2,832.8 | 5,957.8 | 0.75x |
| encode | twitter2 | 2,844.0 | 3,281.2 | 2,132.9 | 3,693.2 | 0.77x |
|---|---|---|---|---|---|---|
| decode | esad | 899.3 | 748.5 | 822.3 | 980.3 | 0.92x |
| decode | openrtb | 486.8 | 430.9 | 491.9 | 541.3 | 0.90x |
| decode | small | 398.1 | 343.4 | 433.6 | 434.6 | 0.92x |
| decode | twitter | 834.3 | 831.8 | 701.9 | 846.4 | 0.99x |
| decode | twitter2 | 607.1 | 593.2 | 559.4 | 619.9 | 0.98x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 3,353.9 | 19.5 | 904.2 | 382.6 | 3.71x |
| validate | openrtb | 1,114.5 | 5.1 | 281.9 | 100.4 | 3.95x |
| validate | small | 943.2 | 4.4 | 240.6 | 84.8 | 3.92x |
| validate | twitter | 9,784.5 | 45.2 | 1,717.5 | 863.0 | 5.70x |
| validate | twitter2 | 4,950.5 | 23.4 | 840.8 | 487.8 | 5.89x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 1,678.2 | - | 500.6 | - | 3.35x |
| val_bytes | openrtb | 718.3 | - | 171.4 | - | 4.19x |
| val_bytes | small | 450.5 | - | 159.7 | - | 2.82x |
| val_bytes | twitter | 1,784.5 | - | 557.8 | - | 3.20x |
| val_bytes | twitter2 | 1,376.5 | - | 350.2 | - | 3.93x |
