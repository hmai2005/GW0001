-- Mẫu RS485 gần nhất
SELECT datetime(received,'unixepoch','localtime') AS gio_nhan,
       node, seq, temp_c, rh, rtc
FROM samples ORDER BY received DESC LIMIT 100;

-- Thống kê 24 giờ theo node
SELECT node, COUNT(*) AS so_mau, MIN(temp_c) AS min_C,
       ROUND(AVG(temp_c),2) AS tb_C, MAX(temp_c) AS max_C, ROUND(AVG(rh),2) AS tb_RH
FROM samples WHERE received >= strftime('%s','now') - 86400 GROUP BY node;

-- Analog và RTC
SELECT rtc, seq, ain0_mv/1000.0 AS AIN0_V, ain1_mv/1000.0 AS AIN1_V,
       power_mv/1000.0 AS ADC_V, rail_mv/1000.0 AS nguon_V
FROM analog ORDER BY received DESC LIMIT 100;

-- Nguồn kể cả 0 V
SELECT datetime(received,'unixepoch','localtime') AS gio, power_mv, power, source
FROM status WHERE power_mv IS NOT NULL ORDER BY received DESC LIMIT 100;

-- Cảnh báo và phục hồi
SELECT datetime(received,'unixepoch','localtime') AS gio, kind, mv, uptime, event_id
FROM events ORDER BY received DESC LIMIT 100;

-- Nhật ký đồng bộ SD
SELECT datetime(d.synced,'unixepoch','localtime') AS dong_bo, d.seq, s.node, s.rtc
FROM sd_log d LEFT JOIN samples s ON d.seq=s.seq ORDER BY d.seq DESC LIMIT 100;