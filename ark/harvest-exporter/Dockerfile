# Build from the repo root, so the contract's schemas go in with the exporter:
#   docker build -f ark/harvest-exporter/Dockerfile .
FROM python:3.12-slim
WORKDIR /app
COPY ark/harvest-exporter/requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY contract/schemas /contract/schemas
COPY ark/harvest-exporter/harvest_exporter.py .
USER 65534:65534
EXPOSE 9642
CMD ["python3", "-u", "harvest_exporter.py"]
