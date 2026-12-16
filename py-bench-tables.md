Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 1,429.7 | 1,535.8 | 860.6 | 1,437.4 | 0.93x |
| encode | openrtb | 790.7 | 783.2 | 526.0 | 950.3 | 0.83x |
| encode | small | 475.3 | 376.1 | 326.9 | 443.5 | 1.07x |
| encode | twitter | 2,447.4 | 2,130.5 | 1,541.0 | 3,074.7 | 0.80x |
| encode | twitter2 | 1,567.0 | 1,405.5 | 1,074.2 | 1,931.0 | 0.81x |
|---|---|---|---|---|---|---|
| decode | esad | 440.6 | 392.5 | 404.9 | 511.4 | 0.86x |
| decode | openrtb | 236.6 | 222.7 | 245.8 | 271.2 | 0.87x |
| decode | small | 203.5 | 184.4 | 198.8 | 234.3 | 0.87x |
| decode | twitter | 433.3 | 464.8 | 374.7 | 493.6 | 0.88x |
| decode | twitter2 | 321.5 | 334.2 | 316.5 | 346.6 | 0.93x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 1,642.3 | 9.9 | 437.2 | 198.8 | 3.76x |
| validate | openrtb | 532.5 | 2.5 | 136.8 | 50.6 | 3.89x |
| validate | small | 511.3 | 2.2 | 129.0 | 45.7 | 3.96x |
| validate | twitter | 4,578.1 | 24.1 | 835.0 | 456.6 | 5.48x |
| validate | twitter2 | 2,269.6 | 12.1 | 412.3 | 258.7 | 5.51x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 788.2 | - | 262.4 | - | 3.00x |
| val_bytes | openrtb | 325.8 | - | 92.3 | - | 3.53x |
| val_bytes | small | 227.4 | - | 89.2 | - | 2.55x |
| val_bytes | twitter | 888.1 | - | 315.0 | - | 2.82x |
| val_bytes | twitter2 | 657.3 | - | 201.5 | - | 3.26x |
