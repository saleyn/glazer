Values: MB/s, higher is better.

encode/decode

| test | file | glazer-py | orjson | msgspec | ssrjson | Factor |
|---|---|---|---|---|---|---|
| encode | esad | 2,194.4 | 2,685.5 | 1,284.0 | 2,703.4 | 0.81x |
| encode | openrtb | 1,238.4 | 1,313.0 | 764.4 | 1,575.4 | 0.79x |
| encode | small | 782.1 | 781.6 | 557.6 | 809.7 | 0.97x |
| encode | twitter | 3,417.8 | 3,685.6 | 2,216.1 | 4,439.6 | 0.77x |
| encode | twitter2 | 2,002.3 | 2,109.4 | 1,446.1 | 2,462.1 | 0.81x |
|---|---|---|---|---|---|---|
| decode | esad | 691.6 | 594.7 | 619.8 | 761.0 | 0.91x |
| decode | openrtb | 376.1 | 348.7 | 368.5 | 408.1 | 0.92x |
| decode | small | 318.5 | 299.4 | 327.3 | 352.5 | 0.90x |
| decode | twitter | 645.1 | 651.2 | 538.7 | 635.7 | 0.99x |
| decode | twitter2 | 458.3 | 463.6 | 443.2 | 448.6 | 0.99x |

validate/validate_bytes

| test | file | glazer-py | jsonschema | pydantic | fastjsonschema | Factor |
|---|---|---|---|---|---|---|
| validate | esad | 2,440.1 | 16.0 | 710.5 | 293.1 | 3.43x |
| validate | openrtb | 809.2 | 4.2 | 206.9 | 81.2 | 3.91x |
| validate | small | 697.1 | 3.6 | 205.6 | 66.2 | 3.39x |
| validate | twitter | 7,189.6 | 39.6 | 1,360.9 | 698.7 | 5.28x |
| validate | twitter2 | 3,662.4 | 19.7 | 647.4 | 398.3 | 5.66x |
|---|---|---|---|---|---|---|
| val_bytes | esad | 1,117.6 | - | 408.2 | - | 2.74x |
| val_bytes | openrtb | 504.4 | - | 138.3 | - | 3.65x |
| val_bytes | small | 323.9 | - | 137.2 | - | 2.36x |
| val_bytes | twitter | 1,248.0 | - | 441.4 | - | 2.83x |
| val_bytes | twitter2 | 985.9 | - | 270.4 | - | 3.65x |
