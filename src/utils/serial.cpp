#include <ros/ros.h>
#include <serial/serial.h>
#include <std_msgs/String.h>
#include <thread>
#include <sstream>
#include <vector>
#include <cstring>
#include <iomanip>
#include <limits>
#include <exception>
#include <unistd.h>   // access sleep

serial::Serial ser;

// 包头包尾
const uint8_t CAM_HEAD[2] = {0xFF, 0xFE};
const uint8_t CAM_TAIL[2] = {0xAA, 0xDD};

// 判断设备是否存在
bool deviceExists(const std::string& port) {
    return access(port.c_str(), F_OK) == 0;
}

bool parseBBoxString(const std::string &msg, std::vector<uint8_t> &payload)
{
    std::stringstream ss(msg);
    std::string token;
    std::vector<std::string> tokens;

    while (std::getline(ss, token, ','))
        tokens.push_back(token);

    if (tokens.size() != 5)
        return false;

    // 新增：去除 \r \n 空格（关键修复）
    auto trim = [](std::string &s) {
        s.erase(0, s.find_first_not_of(" \t\r\n"));
        s.erase(s.find_last_not_of(" \t\r\n") + 1);
    };

    for (auto &t : tokens) trim(t);

    int cls = 0;
    float x = 0.f, y = 0.f, z = 0.f, yaw = 0.f;
    try {
        cls = std::stoi(tokens[0]);
        x = std::stof(tokens[1]);
        y = std::stof(tokens[2]);
        z = std::stof(tokens[3]);
        yaw = std::stof(tokens[4]);
    } catch (const std::exception &e) {
        ROS_WARN_STREAM("[serial_bridge] parse error: " << e.what() << " input: " << msg);
        return false;
    }

    // cls==0 合法
    if (cls == 0) {
    }
    else if (cls >= 1 && cls <= 3) {
        if (std::abs(x) < 1e-6)
            return false;
    }
    else {
        return false;
    }

    payload.clear();
    payload.push_back(static_cast<uint8_t>(cls));

    auto append_float = [&](float value) {
        uint8_t bytes[4];
        std::memcpy(bytes, &value, sizeof(float));
        payload.insert(payload.end(), bytes, bytes + 4);
    };

    append_float(x);
    append_float(y);
    append_float(z);
    append_float(yaw);

    return true;
}

//  串口发送（增强稳定性）
void CameraCallback(const std_msgs::String::ConstPtr &msg)
{
    std::vector<uint8_t> payload;
    if (!parseBBoxString(msg->data, payload)) {
        ROS_WARN_STREAM("[serial_bridge] Invalid k4a bbox: " << msg->data);
        return;
    }

    std::vector<uint8_t> packet;
    packet.insert(packet.end(), CAM_HEAD, CAM_HEAD + 2);
    packet.insert(packet.end(), payload.begin(), payload.end());
    packet.insert(packet.end(), CAM_TAIL, CAM_TAIL + 2);

    // 如果串口没开，尝试重连
    if (!ser.isOpen()) {
        ROS_WARN_THROTTLE(2.0, "[serial_bridge] Serial not open, retrying...");
        try {
            if (deviceExists(ser.getPort()))
                ser.open();
            else
                return;
        } catch (...) {
            return;
        }
    }

    try {
        ser.write(packet.data(), packet.size());
    } catch (const std::exception &e) {
        ROS_ERROR_STREAM("[serial_bridge] write failed: " << e.what());

        // 关闭并等待恢复
        try { ser.close(); } catch (...) {}

        sleep(1);

        // 尝试重连
        try {
            if (deviceExists(ser.getPort())) {
                ser.open();
                ROS_INFO("[serial_bridge] Serial reconnected.");
            }
        } catch (...) {
            ROS_WARN("[serial_bridge] Reconnect failed.");
        }
        return;
    }

    // HEX debug
    // std::stringstream dbg;
    // dbg << std::hex << std::uppercase;
    // for (uint8_t b : packet) {
    //     dbg << std::setw(2) << std::setfill('0') << static_cast<int>(b) << " ";
    // }
    // ROS_INFO_STREAM("[serial_bridge] TX Camera -> Serial HEX: " << dbg.str());

    // 可读数值 debug (十进制，用来对坐标)
    if (payload.size() == 17) { // 确保 payload 长度正确 (1字节 cls + 4个 4字节 float)
        int out_cls = payload[0];
        float out_x, out_y, out_z, out_yaw;
        
        // 使用 memcpy 安全地将字节流还原为 float
        std::memcpy(&out_x, &payload[1], sizeof(float));
        std::memcpy(&out_y, &payload[5], sizeof(float));
        std::memcpy(&out_z, &payload[9], sizeof(float));
        std::memcpy(&out_yaw, &payload[13], sizeof(float));

        ROS_INFO_STREAM("[serial_bridge] TX Value : "
                        << "cls=" << out_cls << ", "
                        << std::fixed << std::setprecision(3) // 保留 3 位小数
                        << "x=" << out_x << ", "
                        << "y=" << out_y << ", "
                        << "z=" << out_z << ", "
                        << "yaw=" << out_yaw);
    }
}

//  主函数（增强启动稳定性）
int main(int argc, char **argv)
{
    ros::init(argc, argv, "serial_bridge");
    ros::NodeHandle nh;
    ros::NodeHandle pnh("~");

    std::string port;
    int baud = 115200;

    pnh.param<std::string>("port", port, "/dev/ttyUSB_TTL");
    pnh.param<int>("baud", baud, 115200);
    ROS_INFO_STREAM("Running new version");

    ser.setPort(port);
    ser.setBaudrate(baud);
    serial::Timeout to(serial::Timeout::max(), 1000, 0, 1000, 0);
    ser.setTimeout(to);

    // 启动时等待串口
    while (ros::ok()) {
        try {
            if (!deviceExists(port)) {
                ROS_WARN("[serial_bridge] Waiting for device...");
                sleep(1);
                continue;
            }

            ser.open();

            if (ser.isOpen()) {
                ROS_INFO("[serial_bridge] Serial port opened.");
                break;
            }
        } catch (const std::exception &e) {
            ROS_WARN_STREAM("[serial_bridge] Open failed: " << e.what());
        }

        sleep(1);
    }

    ros::Subscriber sub_camera = nh.subscribe("/k4a/target_info", 10, CameraCallback);
    ros::Publisher pub_rx = nh.advertise<std_msgs::String>("/serial_rx", 10);

    ros::spin();

    if (ser.isOpen()) ser.close();
    return 0;
}