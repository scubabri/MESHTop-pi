# Reverse proxy

The page and `/ws` are the same origin. Forward both, and do not let the proxy close a quiet socket. The server pings every 22 seconds and only drops a client after 60 seconds with no frame.

nginx:

```nginx
location / {
    proxy_pass http://127.0.0.1:8787;
    proxy_http_version 1.1;
    proxy_set_header Host $host;
    proxy_set_header X-Forwarded-Host $host;
    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
    proxy_set_header X-Forwarded-Proto $scheme;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection $http_connection;
    proxy_read_timeout 3600s;
    proxy_send_timeout 3600s;
}
```

Caddy:

```caddy
bs-meshtop.fl240.com {
    reverse_proxy 127.0.0.1:8787 {
        header_up Host {host}
        header_up X-Forwarded-Host {host}
        header_up X-Forwarded-For {remote_host}
        header_up X-Forwarded-Proto {scheme}
        transport http {
            read_timeout 3600s
            write_timeout 3600s
        }
    }
}
```

`Origin: https://bs-meshtop.fl240.com` is accepted. A proxy that leaves `Host` as the upstream address should still send `X-Forwarded-Host`.
