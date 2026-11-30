import pathlib
import socket
import ssl

context = ssl.create_default_context()
with context.wrap_socket(socket.create_connection(('api.vk.com', 443), timeout=15), server_hostname='api.vk.com') as conn:
    root = conn._sslobj.get_verified_chain()[-1].public_bytes()
pathlib.Path('include/vk_root_ca.h').write_text('#pragma once\nstatic const char VK_ROOT_CA[] = R"PEM(\n' + root + '\n)PEM";\n', encoding='ascii')
