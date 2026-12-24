# TLS test fixtures

For the node transport's `tls+tcp://` tests only. These keys are public and
protect nothing; never use them for anything else.

- `ca.pem`: the test CA.
- `node.pem`, `node.key`: a node certificate from that CA, for `localhost`,
  `127.0.0.1` and `::1`, valid for both server and client authentication.
- `other.pem`, `other.key`: a node certificate from a different CA, which
  nodes trusting `ca.pem` must refuse.

All are EC P-256 and valid until 2126. To make them again (OpenSSL 3):

```sh
mkca()   { openssl req -x509 -new -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
             -keyout $1.key -out $1.pem -days 36500 -subj "/CN=$2" \
             -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign"; }
mkleaf() { openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
             -keyout $1.key -out $1.csr -subj "/CN=$3"
           printf "basicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth,clientAuth\nsubjectAltName=DNS:localhost,IP:127.0.0.1,IP:::1\n" > $1.ext
           openssl x509 -req -in $1.csr -CA $2.pem -CAkey $2.key -CAcreateserial -out $1.pem -days 36500 -extfile $1.ext; }
mkca ca "Eta test CA";             mkleaf node ca "Eta test node"
mkca other-ca "Eta other test CA"; mkleaf other other-ca "Eta other test node"
```
