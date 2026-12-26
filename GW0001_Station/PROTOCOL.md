# GW001 • Đấu nối và giao thức

## Chân ESP32-S3 theo source cũ

| Khối | GPIO |
|---|---|
| W5500 SPI | SCK 8, MISO 18, MOSI 17, CS 9, RST 15, INT 16 (không dùng ngắt) |
| Thẻ SD SPI riêng | SCK 11, MISO 10, MOSI 13, CS 12 |
| MAX3485 UART1 | TX 40, RX 42, DIR 41 |
| DS1307 địa chỉ 0x68 | SDA 47, SCL 48 |
| Đo lường | AIN0 2, AIN1 1, nguồn 7 |
| Báo hiệu | LED nguồn/debug 4, Wi-Fi 5, Ethernet 6, còi 14, SW1 21 |

## Modbus RTU

Bo lần lượt hỏi danh sách đã lưu, mặc định địa chỉ 1 và 2, UART 9600 8E1, FC04, offset 0, 2 thanh ghi. Chu kỳ mục tiêu 200 ms mỗi lượt, timeout 300 ms. Đứt bus làm chu kỳ dài hơn. Kiểm tra CRC, node, function, chiều dài, độ ẩm. Mỗi phản hồi hợp lệ có nhiệt độ int16 chia 100 và độ ẩm uint16 chia 100. CRC thấp trước. Yêu cầu mẫu theo thứ tự node như sau.

    01 04 00 00 00 02 71 CB
    02 04 00 00 00 02 71 F8

## Modbus TCP tùy chọn (mặc định tắt, chỉ ánh xạ 2 node ban đầu)

GW001 là server 192.168.10.20:502. Chỉ đọc Input Registers, Unit ID 1, FC04. Dùng MBAP, không thêm CRC RTU. Một client tại một thời điểm, đóng sau 15 giây rỗi, khung dở quá 2 giây thì đóng. Có thể đặt GW_MODBUS_TCP bằng 0 trước khi biên dịch để tắt. Ví dụ đọc cả 24 thanh ghi, transaction ID 1.

    00 01 00 00 00 06 01 04 00 00 00 18

Offset 0 ứng với 30001 khi phần mềm dùng ký hiệu 3xxxx đánh số từ 1. Số 16 bit big-endian. Với uint32, thanh ghi cao đứng trước. Bảng địa chỉ do dự án quy định.

| Offset | Giá trị | Cách đọc |
|---|---|---|
| 0 / 4 | Node 1 / 2 hợp lệ | 1 nếu mẫu dưới 8 giây, 0 nếu hết hạn hoặc chưa đo |
| 1 / 5 | Nhiệt độ | int16 / 100 °C, lỗi 0x8000 |
| 2 / 6 | Độ ẩm | uint16 / 100 %RH, lỗi 0xFFFF |
| 3 / 7 | Tuổi mẫu | ms, 65535 khi chưa đo hoặc quá giới hạn |
| 8 | Hai AI hợp lệ | 0 hoặc 1 |
| 9, 10 | AIN0, AIN1 trước chia áp | mV, hệ số 3,4 theo 24 kΩ và 10 kΩ |
| 11, 12 | GPIO2, GPIO1 | mV tại ADC |
| 13, 14 | GPIO7, +5VD ước tính | mV tại ADC và mV nhân 2 |
| 15 | Nguồn | 0 học mức, 1 bình thường, 2 cảnh báo |
| 16 | SD | 1 sẵn sàng, 0 lỗi hoặc chưa sẵn sàng |
| 17 | Wi-Fi | 0 tắt, 1 đã bật chưa có IP, 2 đã kết nối |
| 18–19 | SEQ | uint32 |
| 20–21 | ACK | uint32 |
| 22–23 | Pending | uint32, số bản ghi chờ |

AI và nguồn không hợp lệ trả 0xFFFF tại các ô đo liên quan. Đọc cờ trước khi dùng giá trị. Ngoại lệ 01 cho hàm không hỗ trợ, 02 cho dải vượt bảng, 03 cho số lượng hoặc độ dài FC04 sai. Modbus nhận mẫu RTU sau kiểm tra, dashboard nhận LIVE sau ghi SD. Có thể lệch thời điểm. Không dùng kênh Modbus này làm điều khiển thời gian thực hoặc bảo vệ nguồn.

## Kênh ứng dụng trên TCP 5000

Giao thức riêng tương thích app, mỗi dòng điều khiển ASCII kết thúc LF, riêng BIN có tải nhị phân ngay sau LF. Gateway chủ động kết nối laptop. Không gửi file CSV bằng Modbus. STATUS thường mỗi 2 giây khi nguồn tốt. Ký hiệu các trường như sau.

    STATUS,GW001,ETH,-1,1.2.0-LAN,seq,ack,pending,sd,mV,level,otaReady,rtc,ip,action,in0,in1,adc0,adc1,size0,size1,size2,size3,cmdId,radio,joined,wifiIP
    LIVE,GW001,node,seq,uptime_ms,temp_c,humidity,timestamp
    LIVE_ACK,GW001,seq
    BATCH,GW001,row1|row2
    ACKB,GW001,lastSeq,count
    EVENT,GW001,id,POWER_WARNING,uptime_ms,mV
    EVENT,GW001,id,POWER_RECOVERED,uptime_ms,mV
    EVENT_ACK,GW001,id
    POWER,GW001,mV,level

- LIVE chỉ lấy mẫu mới trong RAM. BATCH gửi tối đa 8 dòng CSV chưa ACK. App ghi lịch sử và trả ACKB. Gateway so khớp SEQ cuối và số dòng trước khi ghi checkpoint. Dữ liệu thẻ cũ không bật đèn node online. SD lưu CSV RS485 và nhật ký ACK. Mẫu AI và điện áp nguồn khi bình thường có nhật ký SD riêng.
- AI lấy luân phiên mỗi 40 ms, trung bình 8 lần mỗi kênh. Số đo chưa có dùng -1. RTC hợp lệ dùng ISO 8601 UTC+7, nếu thiếu dùng NA. Nguồn lấy mẫu mỗi 20 ms, học mức 500 ms, dải GPIO7 2350–2650 mV. Sụt từ 50 mV trong 2 mẫu hoặc ra khỏi dải dẫn đến cảnh báo. Phục hồi trong ngưỡng 25 mV trong 2 s. Khi nguồn bất thường, ưu tiên EVENT rồi POWER mỗi khoảng 500 ms nếu kết nối còn hoạt động. Hàng đợi sự kiện chỉ nằm trong RAM, tối đa 8.
- App trả OK, RADIO,id,ON hoặc RADIO,id,OFF trong phản hồi STATUS. cmdId dùng để đối chiếu lệnh. Wi-Fi mặc định tắt. File được yêu cầu bằng READ,id,index,offset,limit, bo trả FILE,GW001,id,offset,hex hoặc ERR ở trường cuối. ID 16 ký tự hex. Mỗi lượt tối đa 768 byte gốc, limit là kích thước khi bắt đầu. Thứ tự index 0..4 là gateway_v2.csv, gateway_test.csv, ack_v2.txt, ack_test.txt, analog.csv. File không tồn tại báo kích thước -1. Chỉ đọc.
- OTA LAN dùng action dạng GW001-LANOTA-v1/bootId/elfId/action. Khi người vận hành chọn file, app trả OTA,LAN trong phản hồi STATUS. Bo mở kết nối TCP 5000 mới, gửi GET_FIRMWARE và LF. App trả 8 byte ASCII GWOTA002, 4 byte độ dài big-endian rồi dữ liệu application. Bo trả OTA_ACTIVATED và LF sau khi Update.end thành công. App chờ bootId khác và mã ELF khớp file đã chọn. Wi-Fi dự phòng dùng cùng định dạng file trên TCP 8000. Không dùng HMAC.

## Station r3

Trường action bổ sung ~X:1.2.3 ngay trước thông tin AI. Dấu chấm phân cách các địa chỉ đang được hỏi. App có thể trả POLL,1.2.3 để thay cả danh sách. Kiểm tra danh sách thực tế trong STATUS tiếp theo. Chỉ nhận 1–16 địa chỉ khác nhau từ 1 đến 247.

Khi thấy phần mở rộng X, app có thể trả READX,id,index,offset,limit thay cho READ. Gateway gửi BIN,GW001,id,offset,length và LF, ngay sau đó là đúng length byte thô (1–4096), không thêm LF cuối. length bằng 0 báo lỗi đọc. App kiểm tra mã tải và vị trí, rồi trả yêu cầu kế tiếp hoặc OK. File tải thủ công dùng kích thước tại lúc mở. BATCH và AIREAD đồng bộ nền vẫn dùng giao thức riêng.

## Nhật ký analog.csv

    log_id,seq,rtc,uptime_ms,ain0_mv,ain1_mv,adc0_mv,adc1_mv,power_adc_mv,rail5_mv,state

File ASCII, kết dòng LF. Mỗi file có một log_id 16 ký tự hex. seq bắt đầu từ 1, độc lập SEQ RS485. Khi boot bo đọc phần đầu và cuối file để khôi phục số thứ tự. Dòng cuối bị cắt sẽ tạm ngừng ghi AI. Không chỉnh sửa file đang dùng.

Trường action trong STATUS có hậu tố ~AI:log_id:seq:size hoặc ~AIERR. App trả AIREAD,offset,limit với giới hạn là kích thước file đã báo. Bo gửi AILOG,GW001,start,end,row1|row2... gồm tối đa 8 dòng. start và end là vị trí byte trước và sau khối, tính cả dòng tiêu đề khi start bằng 0. SQLite ghi bảng analog và analog_cursor trong cùng giao dịch. App chỉ yêu cầu offset mới khi đã ghi xong. Khi gián đoạn, STATUS tiếp theo dùng lại vị trí đã lưu. Các lệnh OTA, Wi-Fi và đọc file thủ công được ưu tiên. Không tác động ACKB hay dữ liệu LIVE.

## Tài liệu tham chiếu

- [Modbus Application Protocol V1.1b3, mục 6.4](https://www.modbus.org/file/secure/modbusprotocolspecification.pdf)
- [Modbus Messaging on TCP/IP Implementation Guide, MBAP](https://www.modbus.org/file/secure/messagingimplementationguide.pdf)
- [Espressif Arduino ESP32, partition table](https://docs.espressif.com/projects/arduino-esp32/en/latest/tutorials/partition_table.html)

## Station r4

Tiền tố B16_ trước action (sau định danh OTA) cùng ~X cho phép app gửi READB với cùng tham số như READX. Số byte mỗi BIN tối đa 16384, khối cuối lấy phần còn lại. Bo vẫn nhận READ và READX. Một lần đọc SD mỗi khối, đóng trước khi gửi để nhường thẻ cho ghi nhật ký. Header và dữ liệu được ghép trước khi gọi client.write từng đoạn tối đa 1460 byte. Mỗi khối chờ một phản hồi ứng dụng. App duy trì một file sd.part trong suốt lượt tải, đóng trước khi đổi tên.

## Station R6
B16_W4_ quảng bá READW. Tham số giống READB. Trong mỗi cửa sổ, bo gửi 0–3 khung PART, sau đó một BIN. PART có cùng header với BIN ngoại trừ từ khóa, đúng 16384 byte và không yêu cầu phản hồi. BIN kết thúc lượt và app trả vị trí kế tiếp hoặc OK. Sau khi đọc xong một khối, nếu thời gian tính từ đầu cửa sổ đạt 90 ms, bo chọn BIN ngay. Đây không phải giới hạn cứng cho thời gian I/O. Khung thiếu hoặc ngắt giữa lượt không được đổi tên thành tệp hoàn chỉnh. READB, READX, READ vẫn hỗ trợ.
