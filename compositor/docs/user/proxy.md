# Proxies

At an office or a school, apps often reach the internet through another computer, a proxy. Add it once in **Settings › Network and VPN**, choose the networks it belongs to, and Andromeda turns it on there and off everywhere else.

## Add a proxy

Press **Add Proxy…** and paste what you were given:

| You have                        | Example                                 |
| ------------------------------- | --------------------------------------- |
| An address                      | `proxy.office.example:8080`             |
| An address with its kind        | `socks5://proxy.office.example:1080`    |
| The link of a setup file (.pac) | `http://proxy.office.example/proxy.pac` |

The page says which kind it is and whether it answers. You can add a proxy that does not answer, for example your office's while you are at home.

- **Use it on** picks the networks. A proxy that names your network is used before one for every network. Single networks need NetworkManager.
- **Go directly to** lists what does not use the proxy, such as `*.office.example, 10.0.0.0/8`. This computer is always direct.
- **Name and password** are kept in your keyring and sent only to the proxy you gave them to. A proxy named by a setup file asks first. The page warns you when the way to the proxy is not encrypted.

Apps that were open when you added your first proxy use it after you reopen them. After that, open apps follow each change of network by themselves.

## When it does not work

The page says why under the proxy's name, and you get one notification. Andromeda never goes around a proxy that does not answer: turn it off in Settings to go directly.

- **Another program set a proxy**: a variable such as `http_proxy` is already set for your session. Apps use that one until you remove it.
- **GNOME's settings name another proxy**: Firefox may use that one.

## What uses it

Apps, the terminal, the store and system updates. An update uses the proxy of the person who started or planned it. On Arch, its packages download one at a time while a proxy is on.

These do not:

- Firmware updates, which their own system service downloads.
- Snap apps. Set theirs with `sudo snap set system proxy.http=…` and `proxy.https=…`.
- Containers of Podman with their own network: `127.0.0.1` is the container there. Start them with `--http-proxy=false` and set the proxy inside.
- An app that ignores the `http_proxy` variables and has its own proxy setting.

A proxy that takes only a Windows sign-in (NTLM or Kerberos) does not work.
