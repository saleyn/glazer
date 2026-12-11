Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 1,595.1 | 2,092.1 | 1,047.6 | 2,067.9 | 0.76x |
| encode | openrtb | 983.1 | 1,045.9 | 621.4 | 1,160.1 | 0.85x |
| encode | small | 630.6 | 586.4 | 428.5 | 653.4 | 0.97x |
| encode | twitter | 3,252.2 | 3,420.2 | 1,887.7 | 4,073.1 | 0.80x |
| encode | twitter2 | 2,010.0 | 2,153.2 | 1,263.9 | 2,443.6 | 0.82x |
|---|---|---|---|---|---|---|
| decode | esad | 560.9 | 502.3 | 539.9 | 663.7 | 0.85x |
| decode | openrtb | 311.0 | 290.6 | 315.4 | 349.2 | 0.89x |
| decode | small | 291.0 | 225.7 | 289.6 | 293.9 | 0.99x |
| decode | twitter | 554.5 | 579.5 | 478.4 | 590.9 | 0.94x |
| decode | twitter2 | 388.2 | 419.6 | 382.2 | 431.2 | 0.90x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 2,070.7 | 13.5 | 539.6 | 254.3 | 3.84x |
| validate | openrtb | 674.6 | 3.5 | 172.2 | 68.4 | 3.92x |
| validate | small | 658.0 | 3.0 | 161.5 | 60.3 | 4.07x |
| validate | twitter | 6,154.8 | 32.0 | 1,093.8 | 593.5 | 5.63x |
| validate | twitter2 | 2,972.6 | 16.4 | 508.9 | 343.4 | 5.84x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 1,061.0 | - | 321.1 | - | 3.30x |
| val_bytes | openrtb | 456.2 | - | 118.1 | - | 3.86x |
| val_bytes | small | 315.9 | - | 106.7 | - | 2.96x |
| val_bytes | twitter | 1,217.8 | - | 403.7 | - | 3.02x |
| val_bytes | twitter2 | 890.9 | - | 248.5 | - | 3.59x |
