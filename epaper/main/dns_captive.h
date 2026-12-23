// Мини DNS-сервер для точки доступа: на любой адрес отвечает IP кубика,
// чтобы телефон сам открыл страницу настройки ("captive portal").
#pragma once
void dns_captive_start(void);
void dns_captive_stop(void);
