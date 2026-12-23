FROM python:3.12-slim
# 本机实测版本 sherpa-onnx 2.0.4
RUN pip install --no-cache-dir sherpa-onnx==2.0.4
WORKDIR /app
COPY gateway.py hotwords.txt corrections.txt ./
# 模型不打进镜像，运行时挂载到 /models（见 docker-compose.yml）
ENV ASR_HOST=0.0.0.0 \
    ASR_PORT=8766 \
    MODEL_DIR=/models/sherpa-onnx-x-asr-zipformer-transducer-zh-en-punct-int8-2026-06-03 \
    HOTWORDS_FILE=/app/hotwords.txt \
    CORRECTIONS_FILE=/app/corrections.txt \
    LOG_DIR=/app/logs \
    TZ=Asia/Shanghai
EXPOSE 8766
CMD ["python3", "gateway.py"]
